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
#include <uiautomation.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cwctype>
#include <string>
#include <utility>

#include "core/com_ptr.h"
#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kMirrorClass[] = L"XianerShell.Mirror";
constexpr wchar_t kTaskListButtonClass[] = L"Taskbar.TaskListButtonAutomationPeer";

// 镜像线程隐藏窗口的私有消息（和它自己的窗口类绑定，不会和 App 的消息冲突）
constexpr UINT kMsgRebuild = WM_APP + 11;
constexpr UINT kMsgActivate = WM_APP + 12;
constexpr UINT kMsgClose = WM_APP + 13;
constexpr UINT_PTR kDebounceTimer = 1;
constexpr UINT_PTR kFallbackTimer = 2;
constexpr UINT kDebounceMs = 180;      // WinEvent 突发事件的去抖窗口
constexpr UINT kFallbackMs = 8000;     // 兜底扫描间隔（≥ 2 秒；实测 5s 时空闲 CPU 0.47%，8s 降到 0.3% 以内）
constexpr ULONGLONG kScanBudgetMs = 500;  // 单次 UIA 扫描的时间预算
constexpr DWORD kConnectionTimeoutMs = 1500;  // IUIAutomation2 连接超时
constexpr DWORD kTransactionTimeoutMs = 800;  // IUIAutomation2 事务超时
constexpr size_t kMaxItems = 64;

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
    return L"shell:AppsFolder\\" + s;
}

bool MirrorItemsEqual(const std::vector<MirrorItem>& a, const std::vector<MirrorItem>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || a[i].title != b[i].title || a[i].iconSource != b[i].iconSource) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------

struct TaskbarMirror::Impl {
    HWND notifyWnd = nullptr;
    UINT notifyMsg = 0;
    HWND threadWnd = nullptr;
    std::thread thread;
    std::atomic<HWND> threadWndAtomic{nullptr};
    std::atomic<unsigned long long> lastScanMsValue{0};

    // 跨线程共享
    mutable std::mutex mutex;
    MirrorSnapshot snapshot;
    std::wstring pendingActivate;
    bool hasPendingActivate = false;
    std::wstring pendingClose;
    bool hasPendingClose = false;

    // 以下只在镜像线程（STA）访问
    ComPtr<IUIAutomation> uia;
    bool uiaInitTried = false;
    ComPtr<IUIAutomationElement> root;
    HWND rootTray = nullptr;
    std::vector<ComPtr<IUIAutomationElement>> elements;
    std::vector<std::wstring> elementIds;
    bool hasPublished = false;
    bool forceWindows = false;  // XIANER_MIRROR_MODE=windows：跳过 UIA，强制走 EnumWindows（诊断/测试用）

    enum class ScanResult { Ok, Unavailable, Aborted };

    bool EnsureUia();
    ScanResult ScanUia(HWND tray, std::vector<MirrorItem>& out, std::vector<ComPtr<IUIAutomationElement>>& outElems,
                       std::vector<std::wstring>& outIds);
    static void ScanWindows(std::vector<MirrorItem>& out);
    void Scan(bool force);
    void ActivateOnThread(const std::wstring& id);
    void CloseOnThread(const std::wstring& id);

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
                L"XianerShell.Launchpad", L"XianerShell.Mirror",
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

void TaskbarMirror::Impl::Scan(bool force) {
    const ULONGLONG start = GetTickCount64();
    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    const bool trayVisible = tray && IsWindowVisible(tray);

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

    const ULONGLONG elapsed = GetTickCount64() - start;
    lastScanMsValue.store(elapsed);

    // 需要持锁比较并发布；元素缓存只在镜像线程访问
    MirrorSnapshot published;
    bool changed = force || !hasPublished;
    {
        std::lock_guard lk(mutex);
        if (!changed) changed = snapshot.fromUia != fromUia || !MirrorItemsEqual(snapshot.items, items);
        if (changed) {
            snapshot.items = items;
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

    if (!changed) {
        hasPublished = true;
        return;
    }
    hasPublished = true;
    log::Line(L"Mirror: %ls snapshot %zu items in %llu ms", fromUia ? L"UIA" : L"windows", published.items.size(),
              elapsed);
    if (notifyWnd && notifyMsg) {
        PostMessageW(notifyWnd, notifyMsg, static_cast<WPARAM>(published.generation), 0);
    }
}

void TaskbarMirror::Impl::ActivateOnThread(const std::wstring& id) {
    if (id.rfind(L"hwnd:", 0) == 0) {
        const HWND target = reinterpret_cast<HWND>(static_cast<uintptr_t>(wcstoull(id.c_str() + 5, nullptr, 16)));
        if (!target || !IsWindow(target)) {
            log::Line(L"Mirror: activate '%ls' -> window gone", id.c_str());
            return;
        }
        if (IsIconic(target)) ShowWindow(target, SW_RESTORE);
        const HWND fg = GetForegroundWindow();
        // 任务栏按钮常见的切换语义：点当前前台窗口就最小化，点其它窗口就切过去
        if (fg == target) {
            ShowWindow(target, SW_MINIMIZE);
            log::Line(L"Mirror: minimize %ls", id.c_str());
            return;
        }
        // 后台进程调用 SetForegroundWindow 会被前台锁拦下；临时附加到前台线程的输入队列绕过它
        const DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        const DWORD selfTid = GetCurrentThreadId();
        const bool attached = (fgTid != 0 && fgTid != selfTid) && AttachThreadInput(selfTid, fgTid, TRUE);
        ShowWindow(target, SW_SHOW);
        BringWindowToTop(target);
        SetForegroundWindow(target);
        SwitchToThisWindow(target, TRUE);
        if (attached) AttachThreadInput(selfTid, fgTid, FALSE);
        const HWND now = GetForegroundWindow();
        bool ok = now == target;
        if (!ok && now) {
            // 有些应用的前台窗口是同一进程里的另一个顶层窗口，同样算切换成功
            DWORD tpid = 0;
            DWORD npid = 0;
            GetWindowThreadProcessId(target, &tpid);
            GetWindowThreadProcessId(now, &npid);
            ok = (tpid != 0 && tpid == npid);
        }
        log::Line(L"Mirror: activate %ls -> %ls", id.c_str(), ok ? L"ok" : L"failed");
        return;
    }

    // UIA 模式：用缓存的元素触发任务栏按钮（Win11 支持 LegacyIAccessible DoDefaultAction，其余走 Invoke）
    size_t idx = elementIds.size();
    for (size_t i = 0; i < elementIds.size(); ++i) {
        if (elementIds[i] == id) {
            idx = i;
            break;
        }
    }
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
            uiaInitTried = false;
            hasPublished = false;  // 强制重新发布一次
            Scan(true);
            return 0;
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

}  // namespace xs
