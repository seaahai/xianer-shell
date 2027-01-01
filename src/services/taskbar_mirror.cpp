#include "services/taskbar_mirror.h"

#include <windows.h>

#include <dwmapi.h>
#include <objbase.h>
#include <ole2.h>
#include <oleauto.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <uiautomation.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <string>
#include <utility>

#include "core/com_ptr.h"
#include "platform/log.h"
#include "services/window_focus.h"

namespace xs {
namespace {

constexpr wchar_t kMirrorClass[] = L"XianerShell.Mirror";
constexpr wchar_t kTaskListButtonClass[] = L"Taskbar.TaskListButtonAutomationPeer";

// 镜像线程隐藏窗口的私有消息（和它自己的窗口类绑定，不会和 App 的消息冲突）
constexpr UINT kMsgRebuild = WM_APP + 11;
constexpr UINT kMsgActivate = WM_APP + 12;
constexpr UINT kMsgClose = WM_APP + 13;
constexpr UINT kMsgActivateTray = WM_APP + 14;
constexpr UINT kMsgTrayMenu = WM_APP + 15;
constexpr UINT kMsgStartMenu = WM_APP + 16;
constexpr UINT kMsgActivateHidden = WM_APP + 17;
constexpr UINT kMsgHiddenContext = WM_APP + 19;
constexpr UINT kMsgStartMenuClose = WM_APP + 20;
constexpr UINT_PTR kDebounceTimer = 1;
constexpr UINT_PTR kFallbackTimer = 2;
constexpr UINT kDebounceMs = 180;      // WinEvent 突发事件的去抖窗口
constexpr UINT kFallbackMs = 8000;     // 兜底扫描间隔（≥ 2 秒；实测 5s 时空闲 CPU 0.47%，8s 降到 0.3% 以内）
constexpr ULONGLONG kScanBudgetMs = 500;  // 单次 UIA 扫描的时间预算
constexpr DWORD kConnectionTimeoutMs = 1500;  // IUIAutomation2 连接超时
constexpr DWORD kTransactionTimeoutMs = 800;  // IUIAutomation2 事务超时
constexpr size_t kMaxItems = 64;
constexpr size_t kMaxTrayItems = 24;

// WinEvent 回调线程（就是镜像线程）私有的 Impl 指针；用 void* 保存避免在命名空间作用域
// 引用 TaskbarMirror 的私有嵌套类型。
thread_local void* g_tlImpl = nullptr;

std::wstring TrimCopy(const std::wstring& s) {
    size_t b = 0;
    size_t e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

bool EndsWithNoCase(const std::wstring& s, const wchar_t* suffix) {
    const size_t n = wcslen(suffix);
    if (s.size() < n) return false;
    return CompareStringOrdinal(s.c_str() + (s.size() - n), static_cast<int>(n), suffix, static_cast<int>(n), TRUE) ==
           CSTR_EQUAL;
}

// 去掉 " - N 个运行窗口" / " - N running windows" 这类尾部计数后缀。
bool StripRunningSuffix(std::wstring& s) {
    const size_t pos = s.rfind(L" - ");
    if (pos == std::wstring::npos) return false;
    size_t i = pos + 3;
    const size_t digitsBegin = i;
    while (i < s.size() && iswdigit(s[i]) != 0) ++i;
    if (i == digitsBegin || i >= s.size() || s[i] != L' ') return false;
    const std::wstring tail = s.substr(i + 1);
    static const wchar_t* kTails[] = {
        L"个运行窗口", L"个窗口", L"running window", L"running windows", L"个运行中的窗口",
    };
    for (const wchar_t* t : kTails) {
        if (CompareStringOrdinal(tail.c_str(), static_cast<int>(tail.size()), t, static_cast<int>(wcslen(t)), TRUE) ==
            CSTR_EQUAL) {
            s.resize(pos);
            return true;
        }
    }
    return false;
}

}  // namespace

std::wstring MirrorDisplayName(const std::wstring& buttonName) {
    std::wstring s = TrimCopy(buttonName);
    // 状态后缀可能叠加（"…… - 2 个运行窗口 已固定"），最多剥三层
    for (int round = 0; round < 3; ++round) {
        bool stripped = false;
        if (EndsWithNoCase(s, L" 已固定")) {
            s.resize(s.size() - wcslen(L" 已固定"));
            stripped = true;
        } else if (EndsWithNoCase(s, L" Pinned")) {
            s.resize(s.size() - wcslen(L" Pinned"));
            stripped = true;
        } else if (StripRunningSuffix(s)) {
            stripped = true;
        }
        if (!stripped) break;
        s = TrimCopy(s);
    }
    return s;
}

std::wstring MirrorAumidFromAutomationId(const std::wstring& automationId) {
    const std::wstring s = TrimCopy(automationId);
    if (s.size() >= 6 && CompareStringOrdinal(s.c_str(), 6, L"Appid:", 6, TRUE) == CSTR_EQUAL) {
        return TrimCopy(s.substr(6));
    }
    return s;
}

std::wstring MirrorIconSourceForAumid(const std::wstring& aumid) {
    const std::wstring s = TrimCopy(aumid);
    if (s.empty()) return {};
    // 经典桌面应用的任务栏 AutomationId 就是 exe 路径（如 D://xianer-shell//...//Xianer.exe）：
    // 直接按路径提取图标；只有真正的 AUMID（UWP/固定项）才走 shell:AppsFolder\<AUMID>。
    if (GetFileAttributesW(s.c_str()) != INVALID_FILE_ATTRIBUTES) return s;
    return L"shell:AppsFolder\\" + s;
}

bool MirrorItemsEqual(const std::vector<MirrorItem>& a, const std::vector<MirrorItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].title != b[i].title || a[i].iconSource != b[i].iconSource) return false;
    }
    return true;
}

std::wstring TrayCleanName(const std::wstring& tooltip) {
    std::wstring s = tooltip;
    const size_t nl = s.find_first_of(L"\r\n");
    if (nl != std::wstring::npos) s.resize(nl);
    return TrimCopy(s);
}

std::wstring TrayGlyphFromText(const std::wstring& text) {
    if (text.size() != 1) return {};
    const wchar_t ch = text[0];
    if (iswspace(ch) != 0) return {};
    return std::wstring(1, ch);
}

std::wstring TrayItemId(const std::wstring& className, const std::wstring& glyph, const std::wstring& name,
                        size_t index) {
    if (!glyph.empty()) {
        std::wstring cls = className;
        static const wchar_t kPrefix[] = L"SystemTray.";
        if (cls.rfind(kPrefix, 0) == 0) cls = cls.substr(wcslen(kPrefix));
        return L"tray:" + cls + L":" + glyph;
    }
    if (!name.empty()) return L"tray:app:" + name;
    return L"tray:app:#" + std::to_wstring(index);
}

bool MirrorTrayItemsEqual(const std::vector<TrayItem>& a, const std::vector<TrayItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].name != b[i].name || a[i].glyph != b[i].glyph ||
            a[i].iconSource != b[i].iconSource || a[i].className != b[i].className) {
            return false;
        }
    }
    return true;
}

bool MirrorHiddenIconsEqual(const std::vector<HiddenTrayIcon>& a, const std::vector<HiddenTrayIcon>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].name != b[i].name || a[i].w != b[i].w || a[i].h != b[i].h) return false;
    }
    return true;
}

namespace {

// 抓取屏幕上一块矩形（物理像素，32bpp BGRA，每像素 0x00RRGGBB）。
bool CaptureScreenRect(const RECT& rc, std::vector<uint32_t>* out, int* outW, int* outH) {
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0 || w > 2400 || h > 1600) return false;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!mem || !bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        ReleaseDC(nullptr, screen);
        return false;
    }
    HGDIOBJ old = SelectObject(mem, bmp);
    const BOOL okBlt = BitBlt(mem, 0, 0, w, h, screen, rc.left, rc.top, SRCCOPY);
    SelectObject(mem, old);
    bool ok = false;
    if (okBlt) {
        out->assign(static_cast<const uint32_t*>(bits), static_cast<const uint32_t*>(bits) + static_cast<size_t>(w) * h);
        *outW = w;
        *outH = h;
        ok = true;
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

}  // namespace

// ---------------------------------------------------------------------------

struct TaskbarMirror::Impl {
    HWND notifyWnd = nullptr;
    UINT notifyMsg = 0;
    HWND threadWnd = nullptr;
    std::thread thread;
    std::atomic<HWND> threadWndAtomic{nullptr};
    std::atomic<unsigned long long> lastScanMsValue{0};
    std::atomic<bool> trayEnabled{true};

    // 跨线程共享
    mutable std::mutex mutex;
    MirrorSnapshot snapshot;
    std::wstring pendingActivate;
    bool hasPendingActivate = false;
    std::wstring pendingClose;
    bool hasPendingClose = false;
    std::wstring pendingTrayActivate;
    bool hasPendingTrayActivate = false;
    std::wstring pendingTrayMenu;
    bool hasPendingTrayMenu = false;
    size_t pendingHiddenIndex = 0;
    std::wstring pendingHiddenName;
    bool hasPendingHidden = false;
    size_t pendingHiddenCtxIndex = 0;
    std::wstring pendingHiddenCtxName;
    bool hasPendingHiddenCtx = false;

    // 以下只在镜像线程（STA）访问
    ComPtr<IUIAutomation> uia;
    bool uiaInitTried = false;
    ComPtr<IUIAutomationElement> root;
    HWND rootTray = nullptr;
    std::vector<ComPtr<IUIAutomationElement>> elements;
    std::vector<std::wstring> elementIds;
    std::vector<ComPtr<IUIAutomationElement>> trayElements;
    std::vector<std::wstring> trayElementIds;
    ComPtr<IUIAutomationCondition> traySysCond;      // AutomationId == "SystemTrayIcon"
    ComPtr<IUIAutomationCondition> trayAppCond;      // AutomationId == "NotifyItemIcon"
    bool hasPublished = false;
    bool menuSkipLogged = false;
    bool forceWindows = false;  // XIANER_MIRROR_MODE=windows：跳过 UIA，强制走 EnumWindows（诊断/测试用）
    std::vector<HiddenTrayIcon> hiddenIcons_;  // 溢出浮层里隐藏托盘图标缓存（镜像线程）
    ULONGLONG lastHiddenCapture_ = 0;          // 上次抓取时刻（只用于失败重试节流）
    RECT startMenuDockBar{};                   // 最近一次打开开始菜单时的 Dock 条带矩形（mutex 保护）
    bool hasStartMenuDockBar = false;

    enum class ScanResult { Ok, Unavailable, Aborted };

    bool EnsureUia();
    ScanResult ScanUia(HWND tray, std::vector<MirrorItem>& out, std::vector<ComPtr<IUIAutomationElement>>& outElems,
                       std::vector<std::wstring>& outIds);
    bool ScanTray(std::vector<TrayItem>& out, std::vector<ComPtr<IUIAutomationElement>>& outElems,
                  std::vector<std::wstring>& outIds, ULONGLONG start);
    static void ScanWindows(std::vector<MirrorItem>& out);
    void Scan(bool force);
    void ActivateOnThread(const std::wstring& id);
    void CloseOnThread(const std::wstring& id);
    void ActivateTrayOnThread(const std::wstring& id);
    void TrayContextMenuOnThread(const std::wstring& id);
    void OpenStartMenuOnThread(const RECT* dockBar);
    void RepositionStartMenuAboveDock(const RECT& dockBar);
    bool CloseStartMenuIfOpen();
    ComPtr<IUIAutomationCondition> MakeCond(PROPERTYID prop, const wchar_t* value);
    ComPtr<IUIAutomationElement> FindOverflowElement();
    HWND FindOverflowFlyout(DWORD timeoutMs);
    bool InvokeUia(IUIAutomationElement* el);
    void CloseOverflowFlyout(HWND fly, IUIAutomationElement* flyEl, IUIAutomationElement* overflow);
    bool CaptureHiddenIcons(std::vector<HiddenTrayIcon>& out);
    void ActivateHiddenOnThread(size_t index, const std::wstring& name);
    void ContextMenuHiddenOnThread(size_t index, const std::wstring& name);

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild,
                                      DWORD eventThread, DWORD eventTime);
    void ThreadMain();
};

bool TaskbarMirror::Impl::EnsureUia() {
    if (uia) return true;
    if (uiaInitTried) return false;
    uiaInitTried = true;
    const HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.Put()));
    if (FAILED(hr) || !uia) {
        log::Line(L"Mirror: CoCreateInstance(CUIAutomation) failed (0x%08X)", hr);
        uia.Reset();
        return false;
    }
    ComPtr<IUIAutomation2> uia2;
    if (SUCCEEDED(uia->QueryInterface(IID_PPV_ARGS(uia2.Put()))) && uia2) {
        uia2->put_ConnectionTimeout(kConnectionTimeoutMs);
        uia2->put_TransactionTimeout(kTransactionTimeoutMs);
    }
    return true;
}

TaskbarMirror::Impl::ScanResult TaskbarMirror::Impl::ScanUia(HWND tray, std::vector<MirrorItem>& out,
                                                             std::vector<ComPtr<IUIAutomationElement>>& outElems,
                                                             std::vector<std::wstring>& outIds) {
    if (!EnsureUia()) return ScanResult::Unavailable;
    const ULONGLONG start = GetTickCount64();

    if (!root || rootTray != tray) {
        root.Reset();
        rootTray = tray;
        if (FAILED(uia->ElementFromHandle(tray, root.Put())) || !root) {
            root.Reset();
            return ScanResult::Unavailable;
        }
    }

    // Win11：任务栏按钮的 ClassName 固定为 Taskbar.TaskListButtonAutomationPeer
    ComPtr<IUIAutomationCondition> cond;
    {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(kTaskListButtonClass);
        const HRESULT hr = uia->CreatePropertyCondition(UIA_ClassNamePropertyId, v, cond.Put());
        VariantClear(&v);
        if (FAILED(hr) || !cond) return ScanResult::Unavailable;
    }
    ComPtr<IUIAutomationElementArray> arr;
    HRESULT hr = root->FindAll(TreeScope_Descendants, cond.Get(), arr.Put());
    int len = 0;
    if (SUCCEEDED(hr) && arr) arr->get_Length(&len);

    if (len == 0) {
        // Win10：MSTaskListWClass 里的 Button
        HWND list = nullptr;
        EnumChildWindows(
            tray,
            [](HWND h, LPARAM p) -> BOOL {
                wchar_t cls[64]{};
                if (GetClassNameW(h, cls, 64) == 0) return TRUE;
                if (lstrcmpiW(cls, L"MSTaskListWClass") != 0) return TRUE;
                *reinterpret_cast<HWND*>(p) = h;
                return FALSE;
            },
            reinterpret_cast<LPARAM>(&list));
        if (!list) return ScanResult::Ok;  // 任务栏里没有任何按钮
        ComPtr<IUIAutomationElement> listEl;
        if (FAILED(uia->ElementFromHandle(list, listEl.Put())) || !listEl) return ScanResult::Unavailable;
        VARIANT bv;
        VariantInit(&bv);
        bv.vt = VT_I4;
        bv.lVal = UIA_ButtonControlTypeId;
        ComPtr<IUIAutomationCondition> btnCond;
        if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, bv, btnCond.Put())) || !btnCond) {
            return ScanResult::Unavailable;
        }
        arr.Reset();
        hr = listEl->FindAll(TreeScope_Descendants, btnCond.Get(), arr.Put());
        len = 0;
        if (SUCCEEDED(hr) && arr) arr->get_Length(&len);
        if (len == 0) return ScanResult::Ok;
    }

    out.clear();
    outElems.clear();
    outIds.clear();
    for (int i = 0; i < len && out.size() < kMaxItems; ++i) {
        if (GetTickCount64() - start > kScanBudgetMs) {
            log::Line(L"Mirror: UIA scan exceeded %llu ms budget at button %d/%d", kScanBudgetMs, i, len);
            return ScanResult::Aborted;
        }
        ComPtr<IUIAutomationElement> el;
        if (FAILED(arr->GetElement(i, el.Put())) || !el) continue;
        BSTR bname = nullptr;
        BSTR baid = nullptr;
        el->get_CurrentName(&bname);
        el->get_CurrentAutomationId(&baid);
        std::wstring rawName = bname ? bname : L"";
        std::wstring rawAid = baid ? baid : L"";
        if (bname) SysFreeString(bname);
        if (baid) SysFreeString(baid);

        const std::wstring aumid = MirrorAumidFromAutomationId(rawAid);
        std::wstring title = MirrorDisplayName(rawName);
        if (title.empty()) continue;

        MirrorItem item;
        item.id = aumid.empty() ? (L"name:" + title) : aumid;
        item.title = std::move(title);
        item.iconSource = MirrorIconSourceForAumid(aumid);

        bool dup = false;
        for (const auto& existing : out) {
            if (existing.id == item.id) {
                dup = true;
                break;
            }
        }
        if (dup) continue;

        outIds.push_back(item.id);
        outElems.push_back(std::move(el));
        out.push_back(std::move(item));
    }
    return ScanResult::Ok;
}

static std::wstring ResolveTrayIconSource(const std::wstring& cleanName);

bool TaskbarMirror::Impl::ScanTray(std::vector<TrayItem>& out, std::vector<ComPtr<IUIAutomationElement>>& outElems,
                                   std::vector<std::wstring>& outIds, ULONGLONG start) {
    out.clear();
    outElems.clear();
    outIds.clear();
    if (!EnsureUia() || !root) return true;

    auto makeCond = [this](PROPERTYID prop, const wchar_t* value,
                           ComPtr<IUIAutomationCondition>& outCond) -> bool {
        if (outCond) return true;
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(value);
        const HRESULT hr = uia->CreatePropertyCondition(prop, v, outCond.Put());
        VariantClear(&v);
        return SUCCEEDED(hr) && outCond;
    };
    if (!makeCond(UIA_AutomationIdPropertyId, L"SystemTrayIcon", traySysCond)) return false;
    if (!makeCond(UIA_AutomationIdPropertyId, L"NotifyItemIcon", trayAppCond)) return false;

    auto addElement = [&](ComPtr<IUIAutomationElement> el, bool appIcon) {
        if (!el || out.size() >= kMaxTrayItems) return;
        BSTR bcls = nullptr;
        BSTR bname = nullptr;
        el->get_CurrentClassName(&bcls);
        el->get_CurrentName(&bname);
        std::wstring cls = bcls ? bcls : L"";
        std::wstring rawName = bname ? bname : L"";
        if (bcls) SysFreeString(bcls);
        if (bname) SysFreeString(bname);
        if (cls.rfind(L"SystemTray.", 0) != 0) return;
        // 时钟在灵动岛里显示，显示桌面不是通知图标：都不镜像
        if (cls == L"SystemTray.OmniButton" || cls == L"SystemTray.ShowDesktopButton") return;

        // 托盘按钮里的图标字形在 XAML 的 TextBlock 子元素里（AutomationId "InnerTextBlock"）。
        // 这些文本元素不在 ControlView 里，FindAll 找不到，必须用 RawViewWalker 逐个子元素看。
        std::wstring glyph;
        ComPtr<IUIAutomationTreeWalker> rawWalker;
        if (SUCCEEDED(uia->get_RawViewWalker(rawWalker.Put())) && rawWalker) {
            ComPtr<IUIAutomationElement> child;
            rawWalker->GetFirstChildElement(el.Get(), child.Put());
            for (int guard = 0; child && guard < 8 && glyph.empty(); ++guard) {
                BSTR gname = nullptr;
                child->get_CurrentName(&gname);
                const std::wstring text = gname ? gname : L"";
                if (gname) SysFreeString(gname);
                glyph = TrayGlyphFromText(text);
                ComPtr<IUIAutomationElement> next;
                rawWalker->GetNextSiblingElement(child.Get(), next.Put());
                child = std::move(next);
            }
        }

        const std::wstring name = TrayCleanName(rawName);
        TrayItem item;
        item.className = cls;
        item.name = name;
        if (appIcon) {
            if (name.empty()) return;
            item.iconSource = ResolveTrayIconSource(name);
        } else {
            if (glyph.empty()) return;  // 系统按钮只镜像带字形的（网络/音量/输入法/展开箭头…）
            item.glyph = glyph;
        }
        item.id = TrayItemId(cls, item.glyph, item.name, out.size());
        // 同名字形重复（极少见）：加序号区分，保持 id 稳定
        if (std::find(outIds.begin(), outIds.end(), item.id) != outIds.end()) {
            const std::wstring base = item.id;
            for (size_t n = 2; std::find(outIds.begin(), outIds.end(), item.id) != outIds.end(); ++n) {
                item.id = base + L"#" + std::to_wstring(n);
            }
        }
        outIds.push_back(item.id);
        outElems.push_back(std::move(el));
        out.push_back(std::move(item));
    };

    // 先固定的应用托盘图标，再系统按钮（与任务栏上从左到右的顺序一致）
    const ComPtr<IUIAutomationCondition> conds[] = {trayAppCond, traySysCond};
    const bool appFlags[] = {true, false};
    for (int ci = 0; ci < 2; ++ci) {
        ComPtr<IUIAutomationElementArray> arr;
        const HRESULT hr = root->FindAll(TreeScope_Descendants, conds[ci].Get(), arr.Put());
        if (FAILED(hr) || !arr) continue;
        int len = 0;
        arr->get_Length(&len);
        for (int i = 0; i < len && out.size() < kMaxTrayItems; ++i) {
            if (GetTickCount64() - start > kScanBudgetMs) {
                log::Line(L"Tray: scan exceeded %llu ms budget at button %d/%d", kScanBudgetMs, i, len);
                return false;
            }
            ComPtr<IUIAutomationElement> el;
            if (FAILED(arr->GetElement(i, el.Put())) || !el) continue;
            addElement(el, appFlags[ci]);
        }
    }
    return true;
}

void TaskbarMirror::Impl::ScanWindows(std::vector<MirrorItem>& out) {
    struct State {
        DWORD selfPid;
        std::vector<MirrorItem>* items;
    } state{GetCurrentProcessId(), &out};

    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
            auto* st = reinterpret_cast<State*>(lp);
            if (!IsWindowVisible(hwnd)) return TRUE;
            const int titleLen = GetWindowTextLengthW(hwnd);
            if (titleLen <= 0) return TRUE;
            const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW)) return TRUE;
            if (GetWindow(hwnd, GW_OWNER) != nullptr) return TRUE;

            wchar_t cls[96]{};
            if (GetClassNameW(hwnd, cls, 96) == 0) return TRUE;
            static const wchar_t* kSkip[] = {
                L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Windows.UI.Core.CoreWindow",
                L"ApplicationFrameWindow", L"XianerShell.Dock", L"XianerShell.Host", L"XianerShell.Panel",
                L"XianerShell.Launchpad", L"XianerShell.Mirror", L"XianerShell.Preview", L"XianerShell.TrayPanel",
            };
            for (const wchar_t* s : kSkip) {
                if (lstrcmpiW(cls, s) == 0) return TRUE;
            }

            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
                return TRUE;
            }

            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == 0 || pid == st->selfPid) return TRUE;

            wchar_t path[MAX_PATH * 2]{};
            DWORD pathLen = static_cast<DWORD>(std::size(path));
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!proc) return TRUE;
            const BOOL got = QueryFullProcessImageNameW(proc, 0, path, &pathLen);
            CloseHandle(proc);
            if (!got || pathLen == 0) return TRUE;

            std::wstring title(static_cast<size_t>(titleLen) + 1, L'\0');
            const int n = GetWindowTextW(hwnd, title.data(), titleLen + 1);
            title.resize(n > 0 ? static_cast<size_t>(n) : 0);
            if (title.empty()) return TRUE;

            wchar_t id[32]{};
            swprintf_s(id, L"hwnd:%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(hwnd)));
            if (st->items->size() >= kMaxItems) return FALSE;
            st->items->push_back(MirrorItem{id, std::move(title), path});
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&state));

    // 顺序稳定（z-order 会因激活窗口变化，按 exe + 标题排序避免 Dock 无谓重排）
    std::sort(out.begin(), out.end(), [](const MirrorItem& a, const MirrorItem& b) {
        const int c = _wcsicmp(a.iconSource.c_str(), b.iconSource.c_str());
        if (c != 0) return c < 0;
        return _wcsicmp(a.title.c_str(), b.title.c_str()) < 0;
    });
}

// 任务栏线程弹出了菜单（托盘按钮右键、托盘溢出面板等）时，任务栏的 UIA 树会短暂读不到
// 按钮；此时若照常发布会得到空快照，Dock 上的任务栏项和托盘项会一起消失。用 GUI 线程状态
// 判断菜单模式，命中时保留上一次快照、跳过这一轮扫描。
static bool TaskbarThreadInMenuMode(HWND tray) {
    const DWORD tid = GetWindowThreadProcessId(tray, nullptr);
    if (!tid) return false;
    GUITHREADINFO gti{};
    gti.cbSize = sizeof(gti);
    if (!GetGUIThreadInfo(tid, &gti)) return false;
    return (gti.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE)) != 0;
}

// Win11 的托盘按钮菜单/溢出面板是 explorer 的 Xaml_WindowedPopupClass 顶层窗口；
// 它们打开时任务栏的 UIA 子树会临时返回 0 个按钮（之前 08:42 的实测即如此），
// 所以同样把“explorer 的 XAML 弹窗可见”当作暂不可信状态。
static bool TaskbarPopupOpen(HWND tray) {
    DWORD trayPid = 0;
    GetWindowThreadProcessId(tray, &trayPid);
    if (!trayPid) return false;
    struct Ctx {
        DWORD pid;
        bool found;
    } ctx{trayPid, false};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (!IsWindowVisible(h)) return TRUE;
            // 系统浮层弹出的辅助宿主窗口 style 为 0、没有实际内容（溢出浮层/输入法收起后会残留一会），
            // 不能把它们当菜单打开，否则会长时间推迟扫描
            if ((GetWindowLongW(h, GWL_STYLE) & (WS_POPUP | WS_VISIBLE)) != (WS_POPUP | WS_VISIBLE)) return TRUE;
            wchar_t cls[64]{};
            if (GetClassNameW(h, cls, 64) == 0 || lstrcmpiW(cls, L"Xaml_WindowedPopupClass") != 0) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != c->pid) return TRUE;
            c->found = true;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

void TaskbarMirror::Impl::Scan(bool force) {
    const ULONGLONG start = GetTickCount64();
    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    const bool trayVisible = tray && IsWindowVisible(tray);

    // 菜单打开期间 UIA 读到的按钮列表不可信，保留上一份快照；菜单关闭后的扫描自然恢复
    if (trayVisible && (TaskbarThreadInMenuMode(tray) || TaskbarPopupOpen(tray))) {
        if (!menuSkipLogged) {
            menuSkipLogged = true;
            log::Line(L"Mirror: taskbar menu open, deferring scan");
        }
        lastScanMsValue.store(GetTickCount64() - start);
        return;
    }
    menuSkipLogged = false;

    std::vector<MirrorItem> items;
    std::vector<ComPtr<IUIAutomationElement>> elems;
    std::vector<std::wstring> ids;

    ScanResult result = ScanResult::Unavailable;
    if (trayVisible && !forceWindows) result = ScanUia(tray, items, elems, ids);
    if (result == ScanResult::Aborted) {
        lastScanMsValue.store(GetTickCount64() - start);
        return;  // 保留上一次快照
    }
    const bool fromUia = (result == ScanResult::Ok);
    if (!fromUia) {
        items.clear();
        elems.clear();
        ids.clear();
        ScanWindows(items);
    }

    // 系统托盘按钮（只在 UIA 模式且开关打开时扫描；EnumWindows 兜底模式没有托盘可镜像）
    std::vector<TrayItem> trayItems;
    std::vector<ComPtr<IUIAutomationElement>> trayElems;
    std::vector<std::wstring> trayIds;
    if (fromUia && trayEnabled.load(std::memory_order_relaxed)) {
        if (!ScanTray(trayItems, trayElems, trayIds, start)) {
            lastScanMsValue.store(GetTickCount64() - start);
            return;  // 托盘扫描超预算：保留上一次快照
        }
    }
    // 本次扫描的托盘元素立刻生效：下面的隐藏图标抓取（FindOverflowElement）要用最新元素
    trayElements = std::move(trayElems);
    trayElementIds = std::move(trayIds);

    // 隐藏托盘图标：托盘按钮里存在「显示隐藏的图标」时，启动后打开溢出浮层抓一次屏（之后不再自动/按需重抓）
    if (fromUia && trayEnabled.load(std::memory_order_relaxed)) {
        bool hasOverflow = false;
        for (const auto& t : trayItems) {
            if (t.className == L"SystemTray.NormalButton" && t.name.find(L"隐藏") != std::wstring::npos) hasOverflow = true;
        }
        if (hasOverflow) {
            // 隐藏托盘图标只在启动后抓一次（抓取需要临时打开系统溢出浮层，面板打开/收起后重抓会让
            // 右下角突然弹出系统浮层）；抓取失败（explorer 尚未就绪等）时最多每 60 秒重试一次。
            const ULONGLONG nowCap = GetTickCount64();
            if (hiddenIcons_.empty() && (lastHiddenCapture_ == 0 || nowCap - lastHiddenCapture_ > 60000)) {
                std::vector<HiddenTrayIcon> captured;
                if (CaptureHiddenIcons(captured)) hiddenIcons_ = std::move(captured);
                lastHiddenCapture_ = GetTickCount64();
            }
        } else if (!hiddenIcons_.empty()) {
            hiddenIcons_.clear();
        }
    } else if (!trayEnabled.load(std::memory_order_relaxed)) {
        hiddenIcons_.clear();
    }

    const ULONGLONG elapsed = GetTickCount64() - start;
    lastScanMsValue.store(elapsed);

    // 需要持锁比较并发布；元素缓存只在镜像线程访问
    MirrorSnapshot published;
    bool trayChanged = false;
    bool hiddenChanged = false;
    bool changed = force || !hasPublished;
    {
        std::lock_guard lk(mutex);
        if (!changed) changed = snapshot.fromUia != fromUia || !MirrorItemsEqual(snapshot.items, items);
        trayChanged = !MirrorTrayItemsEqual(snapshot.tray, trayItems);
        hiddenChanged = !MirrorHiddenIconsEqual(snapshot.hidden, hiddenIcons_);
        if (changed || trayChanged || hiddenChanged) {
            snapshot.items = items;
            snapshot.tray = trayItems;
            snapshot.hidden = hiddenIcons_;
            snapshot.fromUia = fromUia;
            snapshot.generation += 1;
        }
        published = snapshot;
    }

    if (fromUia) {
        elements = std::move(elems);
        elementIds = std::move(ids);
    } else {
        elements.clear();
        elementIds.clear();
    }

    if (!changed && !trayChanged) {
        hasPublished = true;
        return;
    }
    hasPublished = true;
    if (changed) {
        log::Line(L"Mirror: %ls snapshot %zu items in %llu ms", fromUia ? L"UIA" : L"windows", published.items.size(),
                  elapsed);
    }
    if (hiddenChanged) {
        log::Line(L"Mirror: hidden %zu icons", published.hidden.size());
    }
    if (trayChanged) {
        log::Line(L"Mirror: tray %zu items", published.tray.size());
        for (const auto& t : published.tray) {
            wchar_t glyphHex[8] = L"----";
            if (!t.glyph.empty()) swprintf_s(glyphHex, L"%04X", static_cast<unsigned>(t.glyph[0]));
            log::Line(L"Tray: item '%ls' glyph=%ls class=%ls icon='%ls'", t.name.c_str(), glyphHex, t.className.c_str(),
                      t.iconSource.c_str());
        }
    }
    if (notifyWnd && notifyMsg) {
        PostMessageW(notifyWnd, notifyMsg, static_cast<WPARAM>(published.generation), 0);
    }
}

static HWND FindWindowForAumid(const std::wstring& aumid);
static HWND FindWindowForPackagedApp(const std::wstring& aumid);

// 任务栏按钮名称里是否带「运行窗口」计数后缀（" - 1 个运行窗口" / " - 1 running window"），
// 用来区分「正在运行」与「仅固定在任务栏上」的按钮。
static bool MirrorNameHasRunningWindows(const std::wstring& name) {
    return name.find(L"个运行窗口") != std::wstring::npos || name.find(L"个运行中的窗口") != std::wstring::npos ||
           name.find(L"running window") != std::wstring::npos;
}

void TaskbarMirror::Impl::ActivateOnThread(const std::wstring& id) {
    // 开始菜单开着时先关掉（否则系统锁前台，切换窗口会被拒绝）；关掉后直接强制切过去，不再做前台最小化
    const bool closedStart = CloseStartMenuIfOpen();
    if (id.rfind(L"hwnd:", 0) == 0) {
        const HWND target = reinterpret_cast<HWND>(static_cast<uintptr_t>(wcstoull(id.c_str() + 5, nullptr, 16)));
        if (!target || !IsWindow(target)) {
            log::Line(L"Mirror: activate '%ls' -> window gone", id.c_str());
            return;
        }
        const bool ok = closedStart ? SwitchToTopLevelWindow(target) : ActivateTopLevelWindow(target);
        log::Line(L"Mirror: activate '%ls' -> %ls", id.c_str(), ok ? L"ok" : L"failed");
        return;
    }

    // 任务栏按钮（Win11 XAML 任务栏）：UIA 的 DoDefaultAction / Invoke 返回 S_OK 但不会切换窗口，
    // 直接按 AUMID / 打包应用找到真实顶层窗口再激活（任务栏隐藏时同样可用）。
    HWND target = FindWindowForAumid(id);
    if (!target) target = FindWindowForPackagedApp(id);
    if (!target && GetFileAttributesW(id.c_str()) != INVALID_FILE_ATTRIBUTES) {
        // 经典桌面应用：任务栏 AutomationId 就是 exe 路径（例如 Xianer 自己的面板窗口），
        // 窗口没有显式 AppUserModelID，按进程映像找主窗口；随后 ActivateTopLevelWindow 做任务栏语义切换
        // （已最小化 → 还原；已在最前 → 最小化；否则切过去）
        target = FindTopLevelWindowForExe(id);
        if (!target) {
            // IsAppWindow 的跳过名单把 XianerShell.Panel 排除了，自己进程的面板窗口要显式补上
            wchar_t self[MAX_PATH]{};
            const DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
            if (n > 0 && n < MAX_PATH && _wcsicmp(self, id.c_str()) == 0) {
                const HWND panel = FindWindowW(L"XianerShell.Panel", nullptr);
                if (panel && IsWindowVisible(panel)) target = panel;
            }
        }
    }
    if (!target && _wcsicmp(id.c_str(), L"Microsoft.Windows.Explorer") == 0) {
        wchar_t windir[MAX_PATH]{};
        if (GetWindowsDirectoryW(windir, MAX_PATH)) {
            target = FindTopLevelWindowForExe(std::wstring(windir) + L"\\explorer.exe");
        }
    }
    if (target) {
        const bool ok = closedStart ? SwitchToTopLevelWindow(target) : ActivateTopLevelWindow(target);
        log::Line(L"Mirror: activate '%ls' -> hwnd %p %ls", id.c_str(), static_cast<void*>(target),
                  ok ? L"ok" : L"failed");
        return;
    }

    // 再按缓存元素的窗口句柄 / 标题兜底（找不到 AppUserModelID 的经典窗口）
    size_t idx = elementIds.size();
    for (size_t i = 0; i < elementIds.size(); ++i) {
        if (elementIds[i] == id) {
            idx = i;
            break;
        }
    }
    bool running = false;
    if (idx < elements.size() && elements[idx]) {
        BSTR bname = nullptr;
        elements[idx]->get_CurrentName(&bname);
        const std::wstring rawName = bname ? bname : L"";
        if (bname) SysFreeString(bname);
        running = MirrorNameHasRunningWindows(rawName);
        UIA_HWND h = 0;
        if (SUCCEEDED(elements[idx]->get_CurrentNativeWindowHandle(&h)) && h) {
            const HWND wh = reinterpret_cast<HWND>(h);
            if (IsWindow(wh) && IsWindowVisible(wh) && ActivateTopLevelWindow(wh)) {
                log::Line(L"Mirror: activate '%ls' -> element hwnd %p ok", id.c_str(), static_cast<void*>(wh));
                return;
            }
        }
        const std::wstring title = MirrorDisplayName(rawName);
        if (!title.empty()) {
            const HWND byTitle = FindTopLevelWindowByTitle(title);
            if (byTitle && ActivateTopLevelWindow(byTitle)) {
                log::Line(L"Mirror: activate '%ls' -> title match hwnd %p ok", id.c_str(),
                          static_cast<void*>(byTitle));
                return;
            }
        }
    }

    // 没有运行窗口：多半是「仅固定在任务栏上」的按钮 → 通过 shell:AppsFolder\<AUMID> 启动
    if (!running && id.rfind(L"name:", 0) != 0) {
        const std::wstring app = L"shell:AppsFolder\\" + id;
        const HINSTANCE r = ShellExecuteW(nullptr, L"open", app.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(r) > 32) {
            log::Line(L"Mirror: launch '%ls' (%ls)", id.c_str(), app.c_str());
            return;
        }
    }

    // 最后试 UIA（Win10 等仍支持按钮默认动作的宿主）
    if (idx < elements.size() && elements[idx]) {
        ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
        HRESULT hr = elements[idx]->GetCurrentPattern(UIA_LegacyIAccessiblePatternId,
                                                       reinterpret_cast<IUnknown**>(legacy.Put()));
        if (SUCCEEDED(hr) && legacy) {
            hr = legacy->DoDefaultAction();
            if (SUCCEEDED(hr)) {
                log::Line(L"Mirror: activate UIA '%ls' -> ok", id.c_str());
                return;
            }
        }
        ComPtr<IUIAutomationInvokePattern> inv;
        hr = elements[idx]->GetCurrentPattern(UIA_InvokePatternId, reinterpret_cast<IUnknown**>(inv.Put()));
        if (SUCCEEDED(hr) && inv) {
            hr = inv->Invoke();
            if (SUCCEEDED(hr)) {
                log::Line(L"Mirror: invoke UIA '%ls' -> ok", id.c_str());
                return;
            }
        }
    }
    log::Line(L"Mirror: activate UIA '%ls' failed, rescanning", id.c_str());
    root.Reset();
    rootTray = nullptr;
    elements.clear();
    elementIds.clear();
    Scan(true);
}

static bool IsCloakedWindow(HWND hwnd) {
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

// 按 AppUserModelID 找该任务栏按钮对应的顶层主窗口。
// Win11 的 XAML 任务栏按钮元素既没有窗口句柄，ProcessId 也是 explorer 的，
// 只能通过窗口自身的 AppUserModelID 属性反查（EnumWindows 按 Z 序，第一个匹配即最上层窗口）。
static HWND FindWindowForAumid(const std::wstring& aumid) {
    if (aumid.empty()) return nullptr;
    struct Ctx {
        const std::wstring* aumid = nullptr;
        HWND found = nullptr;
    } ctx;
    ctx.aumid = &aumid;
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (GetWindow(h, GW_OWNER) != nullptr) return TRUE;
            if (!IsWindowVisible(h)) return TRUE;
            wchar_t title[256]{};
            if (GetWindowTextW(h, title, 256) <= 0) return TRUE;
            if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
            if (IsCloakedWindow(h)) return TRUE;
            ComPtr<IPropertyStore> store;
            if (FAILED(SHGetPropertyStoreForWindow(h, IID_PPV_ARGS(store.Put())))) return TRUE;
            PROPVARIANT pv;
            PropVariantInit(&pv);
            bool match = false;
            if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
                match = _wcsicmp(pv.pwszVal, c->aumid->c_str()) == 0;
            }
            PropVariantClear(&pv);
            if (!match) return TRUE;
            c->found = h;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

static std::wstring WindowExePath(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return {};
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return {};
    wchar_t buf[1024]{};
    DWORD n = static_cast<DWORD>(std::size(buf));
    std::wstring out;
    if (QueryFullProcessImageNameW(proc, 0, buf, &n)) out.assign(buf, n);
    CloseHandle(proc);
    return out;
}

// 给固定在任务栏上的应用托盘图标（没有字形，只有 tooltip 名字）找图标来源：
// 先按窗口标题匹配，再按进程映像名匹配（"WorkBuddy" ↔ WorkBuddy.exe）。
static std::wstring ResolveTrayIconSource(const std::wstring& cleanName) {
    if (cleanName.empty()) return {};
    struct Ctx {
        const std::wstring* name = nullptr;
        std::wstring path;
    } ctx;
    ctx.name = &cleanName;
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (GetWindow(h, GW_OWNER) != nullptr) return TRUE;
            wchar_t title[256]{};
            const int n = GetWindowTextW(h, title, 256);
            if (n <= 0) return TRUE;
            const std::wstring t(title, static_cast<size_t>(n));
            bool match = _wcsicmp(t.c_str(), c->name->c_str()) == 0;
            if (!match && c->name->size() >= 2 && t.size() >= c->name->size()) {
                match = CompareStringOrdinal(t.c_str(), static_cast<int>(c->name->size()), c->name->c_str(),
                                             static_cast<int>(c->name->size()), TRUE) == CSTR_EQUAL;
            }
            if (!match) return TRUE;
            std::wstring path = WindowExePath(h);
            if (path.empty()) return TRUE;
            c->path = std::move(path);
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.path.empty()) return ctx.path;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return {};
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    std::wstring found;
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring exe = pe.szExeFile;
            const size_t dot = exe.rfind(L'.');
            if (dot != std::wstring::npos) exe.resize(dot);
            if (_wcsicmp(exe.c_str(), cleanName.c_str()) != 0) continue;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!proc) continue;
            wchar_t buf[1024]{};
            DWORD len = static_cast<DWORD>(std::size(buf));
            if (QueryFullProcessImageNameW(proc, 0, buf, &len)) found.assign(buf, len);
            CloseHandle(proc);
            if (!found.empty()) break;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// 打包应用：AUMID 形如 "<PackageFamilyName>!<AppId>"，家族名是 "<Name>_<PublisherId>"，
// 而进程映像位于 WindowsApps\<Name>_<Version>_<Arch>_<ResourceId>_<PublisherId>\...
// （目录名不等于家族名，需要按 Name 前缀与 PublisherId 后缀匹配）。
static HWND FindWindowForPackagedApp(const std::wstring& aumid) {
    const size_t bang = aumid.find(L'!');
    if (bang == std::wstring::npos) return nullptr;
    const std::wstring family = aumid.substr(0, bang);
    // 家族名 = <Name>_<PublisherId>（通常只有一个下划线；名字本身也可能含下划线，PublisherId 取最后一段）
    const size_t us = family.find(L'_');
    const size_t lastUs = family.rfind(L'_');
    if (us == std::wstring::npos) return nullptr;
    std::wstring namePart = L"\\windowsapps\\" + family.substr(0, us) + L"_";
    std::wstring pubPart = L"_" + family.substr(lastUs + 1);
    for (auto& ch : namePart) ch = static_cast<wchar_t>(towlower(ch));
    for (auto& ch : pubPart) ch = static_cast<wchar_t>(towlower(ch));
    struct Ctx {
        const std::wstring* namePart = nullptr;
        const std::wstring* pubPart = nullptr;
        HWND found = nullptr;
    } ctx;
    ctx.namePart = &namePart;
    ctx.pubPart = &pubPart;
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (GetWindow(h, GW_OWNER) != nullptr) return TRUE;
            if (!IsWindowVisible(h)) return TRUE;
            wchar_t title[256]{};
            if (GetWindowTextW(h, title, 256) <= 0) return TRUE;
            if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
            if (IsCloakedWindow(h)) return TRUE;
            std::wstring path = WindowExePath(h);
            if (path.empty()) return TRUE;
            for (auto& ch : path) ch = static_cast<wchar_t>(towlower(ch));
            if (path.find(*c->namePart) == std::wstring::npos) return TRUE;
            if (path.find(*c->pubPart) == std::wstring::npos) return TRUE;
            c->found = h;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

void TaskbarMirror::Impl::CloseOnThread(const std::wstring& id) {
    HWND target = nullptr;
    if (id.rfind(L"hwnd:", 0) == 0) {
        target = reinterpret_cast<HWND>(static_cast<uintptr_t>(wcstoull(id.c_str() + 5, nullptr, 16)));
    } else {
        // UIA 模式：先取按钮元素自带的窗口句柄；Win11 的 XAML 任务栏按钮通常返回 0，
        // 再按窗口的 AppUserModelID / 打包应用进程路径反查，最后退回「先激活、再关前台窗口」。
        for (size_t i = 0; i < elementIds.size() && i < elements.size(); ++i) {
            if (elementIds[i] != id || !elements[i]) continue;
            UIA_HWND h = 0;
            if (SUCCEEDED(elements[i]->get_CurrentNativeWindowHandle(&h))) {
                target = reinterpret_cast<HWND>(h);
            }
            break;
        }
        if (!target || !IsWindow(target)) target = FindWindowForAumid(id);
        if (!target || !IsWindow(target)) target = FindWindowForPackagedApp(id);
        if (!target || !IsWindow(target)) {
            const HWND before = GetForegroundWindow();
            ActivateOnThread(id);
            Sleep(180);
            const HWND now = GetForegroundWindow();
            if (before && IsWindow(before) && IsIconic(before)) {
                target = before;  // 原本就是该应用在前台，点击按钮把它最小化了
            } else if (now && now != before) {
                DWORD pid = 0;
                GetWindowThreadProcessId(now, &pid);
                if (pid != GetCurrentProcessId()) target = now;
            }
        }
    }
    if (!target || !IsWindow(target)) {
        log::Line(L"Mirror: close '%ls' -> window not found", id.c_str());
        return;
    }
    // 有些应用的窗口属于子窗口/隐藏宿主，向上找到顶层窗口再发 WM_CLOSE
    const HWND top = GetAncestor(target, GA_ROOT);
    if (top) target = top;
    const BOOL ok = PostMessageW(target, WM_CLOSE, 0, 0);
    log::Line(L"Mirror: close '%ls' -> hwnd %p %ls", id.c_str(), static_cast<void*>(target), ok ? L"posted" : L"failed");
}

void TaskbarMirror::Impl::ActivateTrayOnThread(const std::wstring& id) {
    size_t idx = trayElementIds.size();
    for (size_t i = 0; i < trayElementIds.size(); ++i) {
        if (trayElementIds[i] == id) {
            idx = i;
            break;
        }
    }
    if (idx >= trayElements.size() || !trayElements[idx]) {
        log::Line(L"Tray: activate '%ls' failed, rescanning", id.c_str());
        trayElements.clear();
        trayElementIds.clear();
        Scan(true);
        return;
    }
    ComPtr<IUIAutomationElement> el = trayElements[idx];
    BSTR bname = nullptr;
    el->get_CurrentName(&bname);
    std::wstring label = TrayCleanName(bname ? bname : L"");
    if (bname) SysFreeString(bname);
    if (label.empty()) label = id;

    ComPtr<IUIAutomationInvokePattern> inv;
    HRESULT hr = el->GetCurrentPattern(UIA_InvokePatternId, reinterpret_cast<IUnknown**>(inv.Put()));
    if (SUCCEEDED(hr) && inv && SUCCEEDED(inv->Invoke())) {
        log::Line(L"Tray: activate '%ls' -> ok", label.c_str());
        return;
    }
    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    hr = el->GetCurrentPattern(UIA_LegacyIAccessiblePatternId, reinterpret_cast<IUnknown**>(legacy.Put()));
    if (SUCCEEDED(hr) && legacy && SUCCEEDED(legacy->DoDefaultAction())) {
        log::Line(L"Tray: activate '%ls' (legacy) -> ok", label.c_str());
        return;
    }
    log::Line(L"Tray: activate '%ls' failed, rescanning", label.c_str());
    trayElements.clear();
    trayElementIds.clear();
    Scan(true);
}

void TaskbarMirror::Impl::TrayContextMenuOnThread(const std::wstring& id) {
    size_t idx = trayElementIds.size();
    for (size_t i = 0; i < trayElementIds.size(); ++i) {
        if (trayElementIds[i] == id) {
            idx = i;
            break;
        }
    }
    if (idx >= trayElements.size() || !trayElements[idx]) {
        log::Line(L"Tray: context menu '%ls' -> button gone", id.c_str());
        return;
    }
    ComPtr<IUIAutomationElement> el = trayElements[idx];
    BSTR bname = nullptr;
    el->get_CurrentName(&bname);
    std::wstring label = TrayCleanName(bname ? bname : L"");
    if (bname) SysFreeString(bname);
    if (label.empty()) label = id;

    RECT rc{};
    if (FAILED(el->get_CurrentBoundingRectangle(&rc)) || rc.right <= rc.left || rc.bottom <= rc.top) {
        log::Line(L"Tray: context menu '%ls' -> no bounding rect", label.c_str());
        return;
    }
    const int cx = (rc.left + rc.right) / 2;
    const int cy = (rc.top + rc.bottom) / 2;
    // 完全隐藏任务栏时 Shell_TrayWnd 带 WS_EX_TRANSPARENT（鼠标穿透），注入的右键会落到下层窗口：
    // 发送前临时去掉该样式，点击发出后再恢复；弹出的托盘菜单是独立弹窗，不受影响。
    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    const LONG_PTR trayEx = tray ? GetWindowLongPtrW(tray, GWL_EXSTYLE) : 0;
    const bool restoreTransparent = tray && (trayEx & WS_EX_TRANSPARENT);
    if (restoreTransparent) SetWindowLongPtrW(tray, GWL_EXSTYLE, trayEx & ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT));
    SetCursorPos(cx, cy);
    Sleep(20);
    INPUT in[2]{};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    const UINT sent = SendInput(2, in, sizeof(INPUT));
    if (restoreTransparent) {
        Sleep(180);
        SetWindowLongPtrW(tray, GWL_EXSTYLE, trayEx);
    }
    log::Line(L"Tray: context menu '%ls' at %d,%d -> %ls", label.c_str(), cx, cy, sent == 2 ? L"ok" : L"failed");
}

// 开始菜单打开时系统锁住前台，其它程序 SetForegroundWindow 不会生效：先通过任务栏开始按钮的
// Toggle 状态判断，开着就 Toggle 关掉；返回是否确实关掉了开始菜单。
bool TaskbarMirror::Impl::CloseStartMenuIfOpen() {
    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray || !EnsureUia()) return false;
    if (!root || rootTray != tray) {
        root.Reset();
        rootTray = tray;
        if (FAILED(uia->ElementFromHandle(tray, root.Put()))) {
            root.Reset();
            rootTray = nullptr;
        }
    }
    if (!root) return false;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(L"StartButton");
    ComPtr<IUIAutomationCondition> cond;
    HRESULT hr = uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, cond.Put());
    VariantClear(&v);
    if (FAILED(hr) || !cond) return false;
    ComPtr<IUIAutomationElement> btn;
    if (FAILED(root->FindFirst(TreeScope_Descendants, cond.Get(), btn.Put())) || !btn) return false;
    ComPtr<IUIAutomationTogglePattern> toggle;
    hr = btn->GetCurrentPattern(UIA_TogglePatternId, reinterpret_cast<IUnknown**>(toggle.Put()));
    if (FAILED(hr) || !toggle) return false;
    ToggleState state = ToggleState_Off;
    if (FAILED(toggle->get_CurrentToggleState(&state)) || state != ToggleState_On) return false;
    if (FAILED(toggle->Toggle())) return false;
    Sleep(120);
    log::Line(L"Start: closed before switching window");
    return true;
}

ComPtr<IUIAutomationCondition> TaskbarMirror::Impl::MakeCond(PROPERTYID prop, const wchar_t* value) {
    ComPtr<IUIAutomationCondition> cond;
    if (!uia) return cond;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(value);
    uia->CreatePropertyCondition(prop, v, cond.Put());
    VariantClear(&v);
    return cond;
}

ComPtr<IUIAutomationElement> TaskbarMirror::Impl::FindOverflowElement() {
    for (auto& el : trayElements) {
        if (!el) continue;
        BSTR nm = nullptr;
        el->get_CurrentName(&nm);
        const std::wstring name = nm ? nm : L"";
        if (nm) SysFreeString(nm);
        if (name.find(L"隐藏") != std::wstring::npos) return el;
    }
    return ComPtr<IUIAutomationElement>{};
}

HWND TaskbarMirror::Impl::FindOverflowFlyout(DWORD timeoutMs) {
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        HWND found = nullptr;
        EnumWindows(
            [](HWND h, LPARAM lp) -> BOOL {
                if (!IsWindowVisible(h)) return TRUE;
                wchar_t cls[128]{};
                if (!GetClassNameW(h, cls, 128)) return TRUE;
                if (wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0) {
                    *reinterpret_cast<HWND*>(lp) = h;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&found));
        if (found) return found;
        if (GetTickCount64() - start >= timeoutMs) break;
        Sleep(20);
    }
    return nullptr;
}

bool TaskbarMirror::Impl::InvokeUia(IUIAutomationElement* el) {
    if (!el) return false;
    ComPtr<IUIAutomationInvokePattern> inv;
    if (SUCCEEDED(el->GetCurrentPattern(UIA_InvokePatternId, reinterpret_cast<IUnknown**>(inv.Put()))) && inv &&
        SUCCEEDED(inv->Invoke())) {
        return true;
    }
    ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
    if (SUCCEEDED(el->GetCurrentPattern(UIA_LegacyIAccessiblePatternId, reinterpret_cast<IUnknown**>(legacy.Put()))) &&
        legacy && SUCCEEDED(legacy->DoDefaultAction())) {
        return true;
    }
    return false;
}

void TaskbarMirror::Impl::CloseOverflowFlyout(HWND fly, IUIAutomationElement* flyEl, IUIAutomationElement* overflow) {
    if (overflow) InvokeUia(overflow);  // 再按一次溢出按钮 = 切换关闭
    Sleep(140);
    if (fly && IsWindow(fly) && IsWindowVisible(fly) && flyEl) {
        ComPtr<IUIAutomationWindowPattern> wp;
        if (SUCCEEDED(flyEl->GetCurrentPattern(UIA_WindowPatternId, reinterpret_cast<IUnknown**>(wp.Put()))) && wp) {
            wp->Close();
        }
        Sleep(80);
    }
    if (fly && IsWindow(fly) && IsWindowVisible(fly)) PostMessageW(fly, WM_CLOSE, 0, 0);
}

bool TaskbarMirror::Impl::CaptureHiddenIcons(std::vector<HiddenTrayIcon>& out) {
    out.clear();
    if (!EnsureUia()) return false;
    ComPtr<IUIAutomationElement> overflow = FindOverflowElement();
    if (!overflow) return false;
    if (HWND stale = FindOverflowFlyout(0)) {
        // 之前遗留的溢出浮层：先关掉再打开，保证抓到的是完整内容
        ComPtr<IUIAutomationElement> staleEl;
        uia->ElementFromHandle(stale, staleEl.Put());
        CloseOverflowFlyout(stale, staleEl.Get(), overflow.Get());
        Sleep(120);
    }
    // 打开溢出浮层会把前台从之前的窗口抢走（浮层/taskbar 激活）：先记下原前台，抓完还回去
    const HWND prevFg = GetForegroundWindow();
    if (!InvokeUia(overflow.Get())) return false;
    const HWND fly = FindOverflowFlyout(900);
    if (!fly) {
        log::Line(L"HiddenTray: overflow flyout did not open");
        return false;
    }
    Sleep(280);  // 等淡入动画结束
    RECT fr{};
    ComPtr<IUIAutomationElement> flyEl;
    if (SUCCEEDED(uia->ElementFromHandle(fly, flyEl.Put())) && flyEl) flyEl->get_CurrentBoundingRectangle(&fr);
    if (fr.right - fr.left < 30 || fr.bottom - fr.top < 30) {
        CloseOverflowFlyout(fly, flyEl.Get(), overflow.Get());
        return false;
    }
    std::vector<uint32_t> pixels;
    int sw = 0;
    int sh = 0;
    const bool grabbed = CaptureScreenRect(fr, &pixels, &sw, &sh);
    bool ok = false;
    if (grabbed && flyEl) {
        ComPtr<IUIAutomationCondition> cond = MakeCond(UIA_AutomationIdPropertyId, L"NotifyItemIcon");
        ComPtr<IUIAutomationElementArray> arr;
        if (cond && SUCCEEDED(flyEl->FindAll(TreeScope_Descendants, cond.Get(), arr.Put())) && arr) {
            int len = 0;
            arr->get_Length(&len);
            for (int i = 0; i < len; ++i) {
                ComPtr<IUIAutomationElement> el;
                if (FAILED(arr->GetElement(i, el.Put())) || !el) continue;
                RECT br{};
                if (FAILED(el->get_CurrentBoundingRectangle(&br))) continue;
                const int cw = br.right - br.left;
                const int ch = br.bottom - br.top;
                const int x0 = br.left - fr.left;
                const int y0 = br.top - fr.top;
                if (cw <= 0 || ch <= 0 || x0 < 0 || y0 < 0 || x0 + cw > sw || y0 + ch > sh) continue;
                BSTR nm = nullptr;
                el->get_CurrentName(&nm);
                HiddenTrayIcon icon;
                icon.name = TrimCopy(nm ? nm : L"");
                if (nm) SysFreeString(nm);
                icon.w = cw;
                icon.h = ch;
                icon.bgra.resize(static_cast<size_t>(cw) * ch);
                for (int y = 0; y < ch; ++y) {
                    memcpy(icon.bgra.data() + static_cast<size_t>(y) * cw,
                           pixels.data() + static_cast<size_t>(y0 + y) * sw + x0, static_cast<size_t>(cw) * 4);
                }
                out.push_back(std::move(icon));
            }
            ok = !out.empty();
        }
    }
    CloseOverflowFlyout(fly, flyEl.Get(), overflow.Get());
    // 浮层关闭后前台通常落回任务栏：把焦点还给抓取前的窗口，避免用户正在用的窗口失焦
    if (prevFg && IsWindow(prevFg) && GetForegroundWindow() != prevFg) {
        Sleep(40);
        SetForegroundWindow(prevFg);
    }
    log::Line(L"HiddenTray: captured %zu icon(s) from %dx%d flyout", out.size(), sw, sh);
    return ok;
}

void TaskbarMirror::Impl::ActivateHiddenOnThread(size_t index, const std::wstring& name) {
    if (!EnsureUia()) return;
    ComPtr<IUIAutomationElement> overflow = FindOverflowElement();
    if (!overflow) {
        log::Line(L"HiddenTray: activate '%ls' -> overflow button gone", name.c_str());
        return;
    }
    if (!InvokeUia(overflow.Get())) return;
    const HWND fly = FindOverflowFlyout(900);
    if (!fly) {
        log::Line(L"HiddenTray: activate '%ls' -> flyout did not open", name.c_str());
        return;
    }
    Sleep(240);
    ComPtr<IUIAutomationElement> flyEl;
    ComPtr<IUIAutomationElement> chosen;
    bool matchedByName = false;
    if (SUCCEEDED(uia->ElementFromHandle(fly, flyEl.Put())) && flyEl) {
        ComPtr<IUIAutomationCondition> cond = MakeCond(UIA_AutomationIdPropertyId, L"NotifyItemIcon");
        ComPtr<IUIAutomationElementArray> arr;
        if (cond && SUCCEEDED(flyEl->FindAll(TreeScope_Descendants, cond.Get(), arr.Put())) && arr) {
            int len = 0;
            arr->get_Length(&len);
            ComPtr<IUIAutomationElement> atIndex;
            for (int i = 0; i < len; ++i) {
                ComPtr<IUIAutomationElement> el;
                if (FAILED(arr->GetElement(i, el.Put())) || !el) continue;
                if (static_cast<size_t>(i) == index) atIndex = el;
                if (!name.empty() && !matchedByName) {
                    BSTR nm = nullptr;
                    el->get_CurrentName(&nm);
                    const std::wstring nmTrim = TrimCopy(nm ? nm : L"");
                    if (nm) SysFreeString(nm);
                    if (nmTrim == name) {
                        chosen = el;
                        matchedByName = true;
                    }
                }
            }
            if (!chosen) chosen = atIndex;
        }
    }
    const bool ok = chosen && InvokeUia(chosen.Get());
    Sleep(160);
    if (IsWindow(fly) && IsWindowVisible(fly)) CloseOverflowFlyout(fly, flyEl.Get(), overflow.Get());
    log::Line(L"HiddenTray: activate '%ls' [%zu] (%ls) -> %ls", name.c_str(), index,
              matchedByName ? L"name" : L"index", ok ? L"ok" : L"failed");
}

namespace {
struct NewMenuSearch {
    const std::vector<HWND>* before = nullptr;
    HWND menu = nullptr;
};

// 托盘图标的右键菜单不一定都是 Win32 的 #32768：Electron/Chromium 应用（ChatGPT、WorkBuddy 等）
// 在自己的 Chrome_WidgetWin_* 窗口里画菜单，网易云是 MenuWnd，Qt 应用是 Qt5QWindowPopup*。
// 所以按「右键后新冒出来的、足够大的顶层窗口」认菜单；尺寸过滤排除 explorer 的图标名 tooltip
// （Xaml_WindowedPopupClass，63px 高）和 XAML 岛留下的小碎片（约 12×14）。
BOOL CALLBACK FindNewMenuProc(HWND h, LPARAM lp) {
    auto* s = reinterpret_cast<NewMenuSearch*>(lp);
    if (!IsWindowVisible(h)) return TRUE;
    if (std::find(s->before->begin(), s->before->end(), h) != s->before->end()) return TRUE;
    wchar_t cls[64]{};
    if (GetClassNameW(h, cls, 64) == 0) return TRUE;
    if (wcscmp(cls, L"TopLevelWindowForOverflowXamlIsland") == 0) return TRUE;  // 溢出浮层自身
    RECT r{};
    if (!GetWindowRect(h, &r)) return TRUE;
    const int w = r.right - r.left;
    const int hgt = r.bottom - r.top;
    if (w < 80 || hgt < 75) return TRUE;
    s->menu = h;
    return FALSE;
}

void CollectVisibleWindows(std::vector<HWND>& out) {
    out.clear();
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            if (IsWindowVisible(h)) reinterpret_cast<std::vector<HWND>*>(lp)->push_back(h);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
}

struct TooltipSearch {
    const std::vector<HWND>* before = nullptr;
    POINT around{};
    HWND tip = nullptr;
};

// 溢出浮层里图标被悬停后，explorer 会弹图标名 tooltip（Xaml_WindowedPopupClass，约 63px 高）。
// 它可能晚到：浮层都收起了才冒出来，在光标旁挂成一个像空菜单的小框 —— 找到就藏掉。
BOOL CALLBACK FindNewTooltipProc(HWND h, LPARAM lp) {
    auto* s = reinterpret_cast<TooltipSearch*>(lp);
    if (!IsWindowVisible(h)) return TRUE;
    if (std::find(s->before->begin(), s->before->end(), h) != s->before->end()) return TRUE;
    wchar_t cls[64]{};
    if (GetClassNameW(h, cls, 64) == 0 || wcscmp(cls, L"Xaml_WindowedPopupClass") != 0) return TRUE;
    RECT r{};
    if (!GetWindowRect(h, &r)) return TRUE;
    const int w = r.right - r.left;
    const int hgt = r.bottom - r.top;
    if (w < 40 || hgt < 30 || hgt > 100) return TRUE;
    const int cx = (r.left + r.right) / 2;
    const int cy = (r.top + r.bottom) / 2;
    if (cx < s->around.x - 420 || cx > s->around.x + 420 || cy < s->around.y - 420 || cy > s->around.y + 420) return TRUE;
    s->tip = h;
    return FALSE;
}
}  // namespace

void TaskbarMirror::Impl::ContextMenuHiddenOnThread(size_t index, const std::wstring& name) {
    if (!EnsureUia()) return;
    ComPtr<IUIAutomationElement> overflow = FindOverflowElement();
    if (!overflow) {
        log::Line(L"HiddenTray: menu '%ls' -> overflow button gone", name.c_str());
        return;
    }
    // 用户在控制中心隐藏图标格上的右键位置：菜单要在这里弹出，而不是跳到屏幕右下角
    POINT userPt{};
    GetCursorPos(&userPt);
    std::vector<HWND> windowsBefore;
    CollectVisibleWindows(windowsBefore);
    if (!InvokeUia(overflow.Get())) return;
    const HWND fly = FindOverflowFlyout(900);
    if (!fly) {
        log::Line(L"HiddenTray: menu '%ls' -> flyout did not open", name.c_str());
        return;
    }
    // 溢出浮层不要露出来：立刻用窗口区域把它裁到只剩左上角 1px（区域仍非空，UIA 照常可读，
    // 也照常能命中测试），随后只把目标图标那一小块区域露在光标下面，菜单弹出后立刻关掉浮层。
    if (HRGN emptyRgn = CreateRectRgn(0, 0, 1, 1)) SetWindowRgn(fly, emptyRgn, TRUE);
    // 溢出浮层默认弹在任务栏右下角：先立刻把它挪到用户光标附近，避免右下角闪出；
    // 找到目标图标后，再把浮层精确对齐到「图标中心 = 用户光标」，右键就在原地弹出菜单。
    RECT fr{};
    GetWindowRect(fly, &fr);
    SetWindowPos(fly, nullptr, userPt.x - (fr.right - fr.left) / 2, userPt.y - (fr.bottom - fr.top) / 2, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    Sleep(260);
    ComPtr<IUIAutomationElement> flyEl;
    // 收尾：先让浮层自己 WindowPattern::Close（复位任务栏溢出开关状态），再兜底关闭/隐藏，
    // 最后在窗口不可见时恢复区域，避免下次系统自己打开溢出浮层时仍被裁掉。
    const auto dismissFlyout = [fly, &flyEl, &overflow]() {
        if (!IsWindow(fly)) return;
        if (IsWindowVisible(fly)) {
            if (flyEl) {
                ComPtr<IUIAutomationWindowPattern> wp;
                if (SUCCEEDED(flyEl->GetCurrentPattern(UIA_WindowPatternId, reinterpret_cast<IUnknown**>(wp.Put()))) &&
                    wp) {
                    wp->Close();
                }
                Sleep(80);
            }
            if (IsWindow(fly) && IsWindowVisible(fly)) PostMessageW(fly, WM_CLOSE, 0, 0);
            Sleep(60);
            if (IsWindow(fly) && IsWindowVisible(fly)) ShowWindow(fly, SW_HIDE);
        }
        if (IsWindow(fly) && !IsWindowVisible(fly)) SetWindowRgn(fly, nullptr, TRUE);
    };
    ComPtr<IUIAutomationElement> chosen;
    bool matchedByName = false;
    if (SUCCEEDED(uia->ElementFromHandle(fly, flyEl.Put())) && flyEl) {
        ComPtr<IUIAutomationCondition> cond = MakeCond(UIA_AutomationIdPropertyId, L"NotifyItemIcon");
        ComPtr<IUIAutomationElementArray> arr;
        if (cond && SUCCEEDED(flyEl->FindAll(TreeScope_Descendants, cond.Get(), arr.Put())) && arr) {
            int len = 0;
            arr->get_Length(&len);
            ComPtr<IUIAutomationElement> atIndex;
            for (int i = 0; i < len; ++i) {
                ComPtr<IUIAutomationElement> el;
                if (FAILED(arr->GetElement(i, el.Put())) || !el) continue;
                if (static_cast<size_t>(i) == index) atIndex = el;
                if (!name.empty() && !matchedByName) {
                    BSTR nm = nullptr;
                    el->get_CurrentName(&nm);
                    const std::wstring nmTrim = TrimCopy(nm ? nm : L"");
                    if (nm) SysFreeString(nm);
                    if (nmTrim == name) {
                        chosen = el;
                        matchedByName = true;
                    }
                }
            }
            if (!chosen) chosen = atIndex;
        }
    }
    RECT br{};
    if (!chosen || FAILED(chosen->get_CurrentBoundingRectangle(&br)) || br.right <= br.left ||
        br.bottom <= br.top) {
        dismissFlyout();
        log::Line(L"HiddenTray: menu '%ls' [%zu] -> icon not found in flyout", name.c_str(), index);
        return;
    }
    // 精确对齐：图标中心移到 userPt 后直接原地右键
    GetWindowRect(fly, &fr);
    const int iconCx = (br.left + br.right) / 2;
    const int iconCy = (br.top + br.bottom) / 2;
    const int dx = userPt.x - iconCx;
    const int dy = userPt.y - iconCy;
    SetWindowPos(fly, nullptr, fr.left + dx, fr.top + dy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    GetWindowRect(fly, &fr);
    {
        // 只露光标下面 3×3 像素：浮层几乎不可见，但指针仍命中该图标，右键菜单照常弹出
        const int cx = userPt.x - fr.left;
        const int cy = userPt.y - fr.top;
        if (HRGN spot = CreateRectRgn(cx - 1, cy - 1, cx + 2, cy + 2)) SetWindowRgn(fly, spot, TRUE);
    }
    Sleep(30);  // 3×3 区域生效就右键；光标在图标上停留越短越不容易触发系统图标 tooltip
    INPUT in[2]{};
    in[0].type = INPUT_MOUSE;
    in[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    in[1].type = INPUT_MOUSE;
    in[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    const UINT sent = SendInput(2, in, sizeof(INPUT));
    // 右键已送达图标：立刻把溢出浮层重新缩回 1×1，别让它继续当悬停目标。
    // 菜单由托盘图标应用/explorer 自己弹出，与浮层之后是否可见无关。
    Sleep(24);
    if (IsWindow(fly)) {
        if (HRGN tiny = CreateRectRgn(0, 0, 1, 1)) SetWindowRgn(fly, tiny, TRUE);
    }
    // 等真实菜单窗口出现（#32768 / Chromium 的 Chrome_WidgetWin_* / Qt 的 MenuWnd 等），记录其矩形
    HWND menu = nullptr;
    const ULONGLONG waitStart = GetTickCount64();
    while (GetTickCount64() - waitStart < 550) {
        NewMenuSearch search;
        search.before = &windowsBefore;
        EnumWindows(FindNewMenuProc, reinterpret_cast<LPARAM>(&search));
        if (search.menu) {
            menu = search.menu;
            break;
        }
        Sleep(25);
    }
    Sleep(110);
    // 弹出菜单后收起溢出浮层（菜单属于托盘应用，是独立弹窗，不受影响）
    dismissFlyout();
    RECT mr{};
    if (menu && IsWindow(menu)) GetWindowRect(menu, &mr);
    log::Line(L"HiddenTray: context menu '%ls' [%zu] (%ls) at %d,%d -> %ls (menu %ld,%ld %ldx%ld)", name.c_str(),
              index, matchedByName ? L"name" : L"index", userPt.x, userPt.y, sent == 2 ? L"ok" : L"failed",
              static_cast<long>(mr.left), static_cast<long>(mr.top), static_cast<long>(mr.right - mr.left),
              static_cast<long>(mr.bottom - mr.top));
    // 兜底：已排队的图标 tooltip 可能还在路上（几百毫秒后才显示）；出现就立刻藏掉
    const ULONGLONG tipStart = GetTickCount64();
    while (GetTickCount64() - tipStart < 700) {
        TooltipSearch ts;
        ts.before = &windowsBefore;
        ts.around = userPt;
        EnumWindows(FindNewTooltipProc, reinterpret_cast<LPARAM>(&ts));
        if (ts.tip) {
            ShowWindow(ts.tip, SW_HIDE);
            log::Line(L"HiddenTray: hid stray icon tooltip");
            break;
        }
        Sleep(45);
    }
}

void TaskbarMirror::Impl::OpenStartMenuOnThread(const RECT* dockBar) {
    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (tray && EnsureUia()) {
        if (!root || rootTray != tray) {
            root.Reset();
            rootTray = tray;
            if (FAILED(uia->ElementFromHandle(tray, root.Put()))) {
                root.Reset();
                rootTray = nullptr;
            }
        }
        if (root) {
            // 任务栏隐藏（分层透明）时 XAML 树仍然可读；开始按钮是 ToggleButton。
            // 注意：开始菜单关闭时对 StartButton 调 UIA Toggle 虽然返回 S_OK，但其它窗口位于前台时
            // 系统前台锁会拦下菜单激活（实测第一个点击无反应，第二次才弹出），所以关闭状态一律改用
            // 模拟 Win 键（与真实键盘一致，任何前台窗口下都能弹出并可恢复原前台窗口）；
            // 仅在菜单已打开（Toggle 状态为 On）时用 UIA Toggle 关闭。
            VARIANT v;
            VariantInit(&v);
            v.vt = VT_BSTR;
            v.bstrVal = SysAllocString(L"StartButton");
            ComPtr<IUIAutomationCondition> cond;
            HRESULT hr = uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, v, cond.Put());
            VariantClear(&v);
            ComPtr<IUIAutomationElement> btn;
            if (SUCCEEDED(hr) && cond &&
                SUCCEEDED(root->FindFirst(TreeScope_Descendants, cond.Get(), btn.Put())) && btn) {
                ComPtr<IUIAutomationTogglePattern> toggle;
                hr = btn->GetCurrentPattern(UIA_TogglePatternId, reinterpret_cast<IUnknown**>(toggle.Put()));
                if (SUCCEEDED(hr) && toggle) {
                    ToggleState state = ToggleState_Off;
                    if (SUCCEEDED(toggle->get_CurrentToggleState(&state)) && state == ToggleState_On &&
                        SUCCEEDED(toggle->Toggle())) {
                        log::Line(L"Start: closed via UIA toggle");
                        return;
                    }
                }
            }
        }
    }
    // 菜单关闭（或 UIA 不可用）时发送 Win 键打开/切换开始菜单
    log::Line(L"Start: toggle via Win key");
    SendStartMenuKey();
    if (dockBar) RepositionStartMenuAboveDock(*dockBar);
}

// 开始菜单卡片所在的宿主窗口 = StartMenuExperienceHost 的 CoreWindow（标题「开始」/“Start”，
// 整屏宽，底边 = 任务栏上沿）。注意它不在普通桌面 EnumWindows 列表里（由 shell 独立呈现），
// 只能用 FindWindowW 取到；关闭时 DWM cloak（IsCloakedWindow），打开时 uncloaked。
// SearchHost 的「搜索」CoreWindow 不是可见的开始菜单卡片，移动它没有任何效果。
static HWND FindStartMenuWindow() {
    HWND h = FindWindowW(L"Windows.UI.Core.CoreWindow", L"开始");
    if (!h) h = FindWindowW(L"Windows.UI.Core.CoreWindow", L"Start");
    return h;
}

// 开始菜单默认贴在（隐藏的）任务栏上沿打开，而浮动 Dock 占着屏幕底边，菜单卡片会盖住 Dock 图标。
// 菜单可见卡片相对窗口底边有固定内边距（16 逻辑像素），窗口上移即可让卡片底边落到 Dock 条带之上；
// 幂等：只有当卡片底边仍低于 Dock 条带上沿 - 间隙 时才移动，重复调用不会继续上移。
void TaskbarMirror::Impl::RepositionStartMenuAboveDock(const RECT& dockBar) {
    HWND win = nullptr;
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 1200) {
        const HWND h = FindStartMenuWindow();
        if (h && IsWindowVisible(h) && !IsCloakedWindow(h)) {
            RECT wr{};
            if (GetWindowRect(h, &wr) && wr.right - wr.left > 300 && wr.bottom - wr.top > 300) {
                win = h;
                break;
            }
        }
        Sleep(25);
    }
    if (!win) {
        log::Line(L"Start: menu window not found, position unchanged");
        return;
    }
    Sleep(160);  // 等展开动画完成再挪
    RECT wr{};
    if (!GetWindowRect(win, &wr)) return;
    if (wr.right <= dockBar.left || wr.left >= dockBar.right) return;  // 与 Dock 不水平重叠
    const HMONITOR mon = MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return;
    int dpi = static_cast<int>(GetDpiForWindow(win));
    if (dpi <= 0) dpi = 96;
    const int inset = MulDiv(16, dpi, 96);  // 卡片底边到窗口底边的内边距（实测 150% 下 24px）
    const int gap = std::max(8, MulDiv(10, dpi, 96));
    const int cardBottom = wr.bottom - inset;
    const int targetCardBottom = dockBar.top - gap;
    if (cardBottom <= targetCardBottom + 2) return;  // 已在 Dock 上方（或本来就不盖 Dock）
    const int newTop = wr.top - (cardBottom - targetCardBottom);
    SetWindowPos(win, nullptr, wr.left, newTop, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    log::Line(L"Start: moved menu above Dock (card bottom %ld -> %d, dock top %ld)", cardBottom,
              targetCardBottom, dockBar.top);
}

LRESULT CALLBACK TaskbarMirror::Impl::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Impl* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<Impl*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TaskbarMirror::Impl::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_TIMER:
            if (wp == kDebounceTimer) {
                KillTimer(hwnd, kDebounceTimer);
                Scan(false);
                return 0;
            }
            if (wp == kFallbackTimer) {
                Scan(false);
                return 0;
            }
            break;
        case kMsgRebuild:
            log::Line(L"Mirror: rebuild requested");
            root.Reset();
            rootTray = nullptr;
            elements.clear();
            elementIds.clear();
            trayElements.clear();
            trayElementIds.clear();
            uiaInitTried = false;
            hasPublished = false;  // 强制重新发布一次
            Scan(true);
            return 0;
        case kMsgActivateTray: {
            std::wstring id;
            {
                std::lock_guard lk(mutex);
                if (!hasPendingTrayActivate) return 0;
                id = std::move(pendingTrayActivate);
                pendingTrayActivate.clear();
                hasPendingTrayActivate = false;
            }
            ActivateTrayOnThread(id);
            return 0;
        }
        case kMsgTrayMenu: {
            std::wstring id;
            {
                std::lock_guard lk(mutex);
                if (!hasPendingTrayMenu) return 0;
                id = std::move(pendingTrayMenu);
                pendingTrayMenu.clear();
                hasPendingTrayMenu = false;
            }
            TrayContextMenuOnThread(id);
            return 0;
        }
        case kMsgActivate: {
            std::wstring id;
            {
                std::lock_guard lk(mutex);
                if (!hasPendingActivate) return 0;
                id = std::move(pendingActivate);
                pendingActivate.clear();
                hasPendingActivate = false;
            }
            ActivateOnThread(id);
            return 0;
        }
        case kMsgClose: {
            std::wstring id;
            {
                std::lock_guard lk(mutex);
                if (!hasPendingClose) return 0;
                id = std::move(pendingClose);
                pendingClose.clear();
                hasPendingClose = false;
            }
            CloseOnThread(id);
            return 0;
        }
        case kMsgStartMenu: {
            RECT bar{};
            bool hasBar = false;
            {
                std::lock_guard lk(mutex);
                hasBar = hasStartMenuDockBar;
                bar = startMenuDockBar;
            }
            OpenStartMenuOnThread(hasBar ? &bar : nullptr);
            return 0;
        }
        case kMsgStartMenuClose: {
            const bool closed = CloseStartMenuIfOpen();
            log::Line(L"Start: close requested by overlay switch -> %ls", closed ? L"closed" : L"not open");
            return 0;
        }
        case kMsgActivateHidden: {
            size_t index = 0;
            std::wstring name;
            {
                std::lock_guard lk(mutex);
                if (!hasPendingHidden) return 0;
                index = pendingHiddenIndex;
                name = std::move(pendingHiddenName);
                pendingHiddenName.clear();
                hasPendingHidden = false;
            }
            ActivateHiddenOnThread(index, name);
            return 0;
        }
        case kMsgHiddenContext: {
            size_t index = 0;
            std::wstring name;
            {
                std::lock_guard lk(mutex);
                if (!hasPendingHiddenCtx) return 0;
                index = pendingHiddenCtxIndex;
                name = std::move(pendingHiddenCtxName);
                pendingHiddenCtxName.clear();
                hasPendingHiddenCtx = false;
            }
            ContextMenuHiddenOnThread(index, name);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CALLBACK TaskbarMirror::Impl::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild,
                                                DWORD, DWORD) {
    auto* self = static_cast<Impl*>(g_tlImpl);
    if (!self || !self->threadWnd) return;
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (event != EVENT_OBJECT_CREATE && event != EVENT_OBJECT_DESTROY && event != EVENT_OBJECT_NAMECHANGE) return;
    // 重复 SetTimer 同一个 id 会重置计时器：把突发事件合并成一次延迟扫描
    SetTimer(self->threadWnd, kDebounceTimer, kDebounceMs, nullptr);
}

void TaskbarMirror::Impl::ThreadMain() {
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    uiaInitTried = false;
    hasPublished = false;
    forceWindows = false;
    root.Reset();
    rootTray = nullptr;
    elements.clear();
    elementIds.clear();
    trayElements.clear();
    trayElementIds.clear();
    {
        wchar_t mode[32]{};
        if (GetEnvironmentVariableW(L"XIANER_MIRROR_MODE", mode, 32) > 0 && _wcsicmp(mode, L"windows") == 0) {
            forceWindows = true;
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Impl::WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kMirrorClass;
    RegisterClassExW(&wc);  // 已注册时失败，忽略

    HWND w = CreateWindowExW(0, kMirrorClass, L"Xianer Mirror", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                             wc.hInstance, this);
    if (!w) {
        log::Line(L"Mirror: CreateWindowEx failed: %lu", GetLastError());
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return;
    }
    threadWnd = w;
    g_tlImpl = this;

    HWINEVENTHOOK hCreate = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_DESTROY, nullptr,
                                            &Impl::WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    HWINEVENTHOOK hName = SetWinEventHook(EVENT_OBJECT_NAMECHANGE, EVENT_OBJECT_NAMECHANGE, nullptr,
                                          &Impl::WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
    SetTimer(w, kFallbackTimer, kFallbackMs, nullptr);
    threadWndAtomic.store(w);
    log::Line(L"Mirror: worker started (STA)");

    Scan(true);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hCreate) UnhookWinEvent(hCreate);
    if (hName) UnhookWinEvent(hName);
    threadWndAtomic.store(nullptr);
    threadWnd = nullptr;
    g_tlImpl = nullptr;
    log::Line(L"Mirror: worker stopped");

    // UIA 对象必须在 CoUninitialize 之前释放
    root.Reset();
    elements.clear();
    elementIds.clear();
    trayElements.clear();
    trayElementIds.clear();
    traySysCond.Reset();
    trayAppCond.Reset();
    uia.Reset();
    if (SUCCEEDED(hrCom)) CoUninitialize();
}

// ---------------------------------------------------------------------------

TaskbarMirror::TaskbarMirror() : impl_(std::make_unique<Impl>()) {}

TaskbarMirror::~TaskbarMirror() { Stop(); }

bool TaskbarMirror::Start(HWND notifyWnd, UINT notifyMsg) {
    if (!impl_ || !notifyWnd || notifyMsg == 0) return false;
    if (impl_->thread.joinable()) return true;
    impl_->notifyWnd = notifyWnd;
    impl_->notifyMsg = notifyMsg;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->hasPendingActivate = false;
        impl_->pendingActivate.clear();
        impl_->hasPendingClose = false;
        impl_->pendingClose.clear();
        impl_->hasPendingTrayActivate = false;
        impl_->pendingTrayActivate.clear();
        impl_->hasPendingTrayMenu = false;
        impl_->pendingTrayMenu.clear();
    }
    Impl* impl = impl_.get();
    impl_->thread = std::thread([impl]() { impl->ThreadMain(); });
    return true;
}

void TaskbarMirror::Stop() {
    if (!impl_) return;
    if (!impl_->thread.joinable()) return;
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, WM_CLOSE, 0, 0);
    impl_->thread.join();
    impl_->threadWndAtomic.store(nullptr);
}

bool TaskbarMirror::running() const noexcept { return impl_ && impl_->thread.joinable(); }

MirrorSnapshot TaskbarMirror::TakeSnapshot() const {
    if (!impl_) return {};
    std::lock_guard lk(impl_->mutex);
    return impl_->snapshot;
}

void TaskbarMirror::RequestRebuild() {
    if (!impl_) return;
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgRebuild, 0, 0);
}

void TaskbarMirror::Activate(const std::wstring& id) {
    if (!impl_ || id.empty()) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->pendingActivate = id;
        impl_->hasPendingActivate = true;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgActivate, 0, 0);
}

void TaskbarMirror::Close(const std::wstring& id) {
    if (!impl_ || id.empty()) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->pendingClose = id;
        impl_->hasPendingClose = true;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgClose, 0, 0);
}

unsigned long long TaskbarMirror::lastScanMs() const noexcept {
    return impl_ ? impl_->lastScanMsValue.load() : 0;
}

void TaskbarMirror::SetTrayEnabled(bool enabled) {
    if (!impl_) return;
    if (impl_->trayEnabled.exchange(enabled) == enabled) return;
    // 线程在跑时立刻重扫发布新快照；未启动时等 Start 后的第一次扫描生效
    const HWND w = impl_->threadWndAtomic.load();
    if (w && impl_->thread.joinable()) PostMessageW(w, kMsgRebuild, 0, 0);
}

void TaskbarMirror::ActivateTray(const std::wstring& id) {
    if (!impl_ || id.empty()) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->pendingTrayActivate = id;
        impl_->hasPendingTrayActivate = true;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgActivateTray, 0, 0);
}

void TaskbarMirror::TrayContextMenu(const std::wstring& id) {
    if (!impl_ || id.empty()) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->pendingTrayMenu = id;
        impl_->hasPendingTrayMenu = true;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgTrayMenu, 0, 0);
}

void TaskbarMirror::ActivateHiddenTray(size_t index, const std::wstring& name) {
    if (!impl_) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->pendingHiddenIndex = index;
        impl_->pendingHiddenName = name;
        impl_->hasPendingHidden = true;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgActivateHidden, 0, 0);
}

void TaskbarMirror::ContextMenuHiddenTray(size_t index, const std::wstring& name) {
    if (!impl_) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->pendingHiddenCtxIndex = index;
        impl_->pendingHiddenCtxName = name;
        impl_->hasPendingHiddenCtx = true;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w) PostMessageW(w, kMsgHiddenContext, 0, 0);
}

void TaskbarMirror::OpenStartMenu(const RECT* dockBar) {
    if (!impl_) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->hasStartMenuDockBar = dockBar != nullptr;
        if (dockBar) impl_->startMenuDockBar = *dockBar;
    }
    const HWND w = impl_->threadWndAtomic.load();
    if (w && impl_->thread.joinable()) {
        PostMessageW(w, kMsgStartMenu, 0, 0);
        return;
    }
    SendStartMenuKey();
}

void TaskbarMirror::CloseStartMenu() {
    if (!impl_) return;
    const HWND w = impl_->threadWndAtomic.load();
    if (w && impl_->thread.joinable()) {
        PostMessageW(w, kMsgStartMenuClose, 0, 0);
        return;
    }
    log::Line(L"Start: close requested but mirror thread is not running");
}

}  // namespace xs
