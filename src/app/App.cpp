#include "app/App.h"

#include <windows.h>

#include <objbase.h>
#include <shellapi.h>

#include <algorithm>
#include <utility>

#include "platform/file_dialog.h"
#include "platform/log.h"
#include "services/account.h"
#include "services/autostart.h"
#include "services/taskbar_hide.h"
#include "services/taskbar_mirror.h"
#include "shell/island_window.h"
#include "shell/launchpad_window.h"
#include "shell/panel_window.h"

namespace xs {
namespace {

constexpr wchar_t kWindowClass[] = L"XianerShell.Host";
constexpr wchar_t kMutexName[] = L"Local\\XianerShell.SingleInstance.v1";
constexpr UINT kMsgTray = WM_APP + 1;
constexpr UINT kMsgWallpaperDone = WM_APP + 2;
constexpr UINT kMsgMirrorSnap = WM_APP + 4;
constexpr UINT kMsgOpenPanel = WM_APP + 5;  // 第二个实例（如点击桌面快捷方式）请求已有实例打开面板
constexpr UINT kCmdExit = 1001;
constexpr UINT kCmdToggleDock = 1002;
constexpr UINT kCmdOpenSettings = 1011;
constexpr UINT kCmdOpenLaunchpad = 1012;
constexpr UINT kCmdAutoStart = 1013;
constexpr UINT kCmdToggleIsland = 1014;
constexpr UINT kCmdToggleDockTray = 1015;
constexpr UINT kCmdToggleHideTaskbar = 1016;
constexpr UINT kCmdPickWallpaper = 1010;
constexpr UINT kCmdFitFirst = 1020;  // 1020..1024 = 五种填充方式
constexpr UINT kCmdDockActivate = 1030;
constexpr UINT kCmdDockClose = 1031;
constexpr UINT kCmdDockOpen = 1032;
constexpr UINT kCmdDockUnpin = 1033;
constexpr UINT kCmdDockMonitorBase = 1100;    // 1100..1119：Dock 所在显示器
constexpr UINT kCmdIslandMonitorBase = 1140;  // 1140..1159：灵动岛所在显示器
constexpr size_t kMaxMenuMonitors = 20;

// 测试用：在目标进程内同步投递一条 WM_DPICHANGED（系统不允许跨进程 PostMessage 该消息），
// 只有 XIANER_TEST_HOOKS=1 时才响应，便于单显示器机器上验证每显示器 DPI 逻辑。
constexpr UINT kMsgTestDpi = WM_APP + 900;
struct TestDpiRequest {
    HWND target = nullptr;
    UINT dpi = 0;
    RECT suggested{};
};
constexpr UINT_PTR kSaveTimerId = 1;
constexpr UINT kSaveDelayMs = 300;

constexpr WallpaperFit kFitOrder[] = {WallpaperFit::Fill, WallpaperFit::Fit, WallpaperFit::Stretch,
                                      WallpaperFit::Center, WallpaperFit::Tile};

// 命令行是否带某个开关（桌面快捷方式用 --panel 启动：开机首启也打开主界面）
bool CommandLineHasArg(const wchar_t* arg) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return false;
    bool found = false;
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], arg) == 0) {
            found = true;
            break;
        }
    }
    LocalFree(argv);
    return found;
}

}  // namespace

App::App(HINSTANCE hinst) : hinst_(hinst) {}

App::~App() = default;

int App::Run(int showCmd) {
    (void)showCmd;

    const bool wantPanel = CommandLineHasArg(L"--panel");

    HANDLE mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (!mutex) {
        log::Line(L"CreateMutex failed: %lu", GetLastError());
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已有实例在跑（通常是从托盘/自启启动的）：把「打开面板」通知投递给它，自己退出
        const HWND host = FindWindowW(kWindowClass, nullptr);
        const BOOL posted = host ? PostMessageW(host, kMsgOpenPanel, 0, 0) : FALSE;
        log::Line(L"Another instance is running, asked %p to open the panel (%ls).", host, posted ? L"ok" : L"failed");
        CloseHandle(mutex);
        return 0;
    }

    // UI 线程用 STA：文件对话框、托盘菜单里的 Shell 扩展都要求单线程套间
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    {
        wchar_t hook[8]{};
        if (GetEnvironmentVariableW(L"XIANER_TEST_HOOKS", hook, 8) > 0 && hook[0] == L'1') testHooks_ = true;
    }

    int rc = 0;
    if (!CreateHostWindow()) {
        log::Line(L"CreateHostWindow failed: %lu", GetLastError());
        rc = 1;
    } else {
        EnsureTray();
        InitSettings();
        wallpaperWorker_.Start(hwnd_, kMsgWallpaperDone);
        dock_ = std::make_unique<DockWindow>(hinst_, settingsData_.dockItems);
        if (dock_->Create()) {
            dock_->SetMonitor(settingsData_.dockMonitor);
            dock_->SetSurfaceStyle(settingsData_.dockSurface);
            if (settingsData_.dockVisible) dock_->Show();
            mirror_ = std::make_unique<TaskbarMirror>();
            dock_->SetRunningActivateHandler([this](const std::wstring& id) {
                if (mirror_) mirror_->Activate(id);
            });
            dock_->SetTrayActivateHandler([this](const std::wstring& id) {
                if (mirror_) mirror_->ActivateTray(id);
            });
            dock_->SetTrayContextMenuHandler([this](const std::wstring& id) {
                log::Line(L"Dock: tray context menu '%ls'", id.c_str());
                if (mirror_) mirror_->TrayContextMenu(id);
            });
            dock_->SetContextMenuHandler([this](const DockContextTarget& t) { ShowDockContextMenu(t); });
            dock_->SetStartHandler([this]() { ToggleLaunchpad(); });
            dock_->SetShowDesktopHandler([this]() { ToggleShowDesktop(); });
            mirror_->SetTrayEnabled(settingsData_.dockTray);
            if (settingsData_.dockVisible) mirror_->Start(hwnd_, kMsgMirrorSnap);
        } else {
            log::Line(L"Dock window unavailable; continuing with tray only.");
            dock_.reset();
        }
        island_ = std::make_unique<IslandWindow>(hinst_);
        if (island_->Create()) {
            island_->SetMonitor(settingsData_.islandMonitor);
            island_->SetSurfaceStyle(settingsData_.islandSurface);
            if (settingsData_.islandVisible) island_->Show();
        } else {
            log::Line(L"Island window unavailable; continuing without it.");
            island_.reset();
        }
        InitPanel();
        ApplyStartupWallpaper();
        // “Dock 代替任务栏”：先修复上次异常退出遗留的屏幕外任务栏，再按设置与 Dock 状态应用
        taskbarHide_.RecoverIfNeeded();
        UpdateTaskbarHide();
        if (wantPanel) ShowSettings();  // 桌面快捷方式带 --panel 启动：直接打开主界面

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
    if (SUCCEEDED(hrCom)) CoUninitialize();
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
    // 应用图标（res/app.ico，资源 id 101）：以 X 为主元素；加载失败退回系统默认图标
    icon_ = static_cast<HICON>(LoadImageW(hinst_, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0, LR_DEFAULTCOLOR | LR_SHARED));
    if (!icon_) icon_ = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIcon = icon_;
    wc.hIconSm = icon_;
    if (!RegisterClassExW(&wc)) return false;

    hwnd_ = CreateWindowExW(0, kWindowClass, L"Xianer", WS_OVERLAPPEDWINDOW,
                            0, 0, 0, 0, nullptr, nullptr, hinst_, this);
    if (!hwnd_) return false;

    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");
    return true;
}

void App::EnsureTray() {
    if (!tray_) tray_ = std::make_unique<TrayIcon>();
    tray_->Add(hwnd_, kMsgTray, icon_, L"Xianer");
}

void App::InitSettings() {
    settings_ = std::make_unique<SettingsStore>(SettingsStore::DefaultPath());
    const SettingsStore::LoadResult r = settings_->Load(settingsData_);
    log::Line(L"Settings: load '%ls' -> result %d", settings_->path().c_str(), static_cast<int>(r));
    // 设置里说已登录，但凭据管理器里没有令牌（被用户或系统清掉）→ 以凭据为准，回到未登录
    if (settingsData_.account.linked && LoadAccountToken().empty()) {
        settingsData_.account = AccountSettings{};
        log::Line(L"Account: token missing from credential manager, marked as logged out");
        MarkSettingsDirty();
    }
    // 首次运行或从损坏中恢复时立刻落一份默认文件，方便用户直接查看/编辑
    if (r == SettingsStore::LoadResult::DefaultsMissing || r == SettingsStore::LoadResult::CorruptBackedUp) {
        if (!settings_->Save(settingsData_)) log::Line(L"Settings: initial save failed");
    }
}

void App::MarkSettingsDirty() {
    if (!hwnd_ || !settings_) return;
    if (saveTimer_ == 0) saveTimer_ = SetTimer(hwnd_, kSaveTimerId, kSaveDelayMs, nullptr);
    if (saveTimer_ == 0) FlushSettings();  // SetTimer 失败时直接落盘，保证状态不丢
}

void App::FlushSettings() {
    if (saveTimer_ && hwnd_) KillTimer(hwnd_, kSaveTimerId);
    saveTimer_ = 0;
    if (!settings_) return;
    if (settings_->Save(settingsData_)) return;
    log::Line(L"Settings: save failed");
}

void App::InitPanel() {
    PanelActions actions;
    actions.setDockVisible = [this](bool visible) { SetDockVisible(visible); };
    actions.setHideTaskbar = [this](bool hide) { SetHideTaskbar(hide); };
    actions.setDockTrayVisible = [this](bool visible) { SetDockTrayVisible(visible); };
    actions.setIslandVisible = [this](bool visible) { SetIslandVisible(visible); };
    actions.setDockItems = [this](std::vector<DockItem> items) { SetDockItems(std::move(items)); };
    actions.setDockSurface = [this](const SurfaceSettings& style) { SetDockSurface(style); };
    actions.setIslandSurface = [this](const SurfaceSettings& style) { SetIslandSurface(style); };
    actions.addDockApp = [this]() { AddDockApp(); };
    actions.setWallpaperFit = [this](WallpaperFit fit) { SetWallpaperFit(fit); };
    actions.pickLocalWallpaper = [this]() { PickLocalWallpaper(); };
    actions.applyOnlineWallpaper = [this](const std::wstring& path, const std::wstring& title) {
        ApplyOnlineWallpaper(path, title);
    };
    actions.accountChanged = [this]() {
        MarkSettingsDirty();
        if (panel_) panel_->Refresh();
    };
    panel_ = std::make_unique<PanelWindow>(hinst_, &settingsData_, std::move(actions));
    launchpad_ = std::make_unique<LaunchpadWindow>(hinst_);
}

void App::ShowLaunchpad() {
    if (launchpad_) launchpad_->Show();
}

void App::ToggleLaunchpad() {
    if (!launchpad_) return;
    if (launchpad_->visible()) {
        launchpad_->Hide();
    } else {
        launchpad_->Show();
    }
}

void App::ToggleShowDesktop() {
    // 与任务栏右下角 peek 等价：Shell 的 Show Desktop 动词（explorer 处理，非阻塞，不注入输入）
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", L"shell:::{3080F90D-D7AD-11D9-BD98-0000947B0257}", nullptr,
                                      nullptr, SW_SHOWNORMAL);
    const bool ok = reinterpret_cast<INT_PTR>(r) > 32;
    log::Line(L"Dock: toggle desktop -> %ls", ok ? L"ok" : L"failed");
}

void App::ShowSettings() {
    if (panel_) panel_->ShowSettings();
}

void App::OnMirrorSnapshot() {
    if (!mirror_ || !dock_) return;
    const MirrorSnapshot snap = mirror_->TakeSnapshot();
    std::vector<DockRunningItem> running;
    running.reserve(snap.items.size());
    for (const auto& it : snap.items) {
        DockRunningItem r;
        r.id = it.id;
        r.name = it.title;
        r.iconSource = it.iconSource;
        running.push_back(std::move(r));
    }
    dock_->SetRunningItems(std::move(running));
    std::vector<DockTrayItem> tray;
    tray.reserve(snap.tray.size());
    for (const auto& it : snap.tray) {
        DockTrayItem t;
        t.id = it.id;
        t.name = it.name;
        t.glyph = it.glyph;
        t.iconSource = it.iconSource;
        tray.push_back(std::move(t));
    }
    dock_->SetTrayItems(std::move(tray));
    log::Line(L"Mirror: applied generation %llu (%ls, %zu items)", snap.generation,
              snap.fromUia ? L"UIA" : L"windows", snap.items.size());
}

void App::ShowDockContextMenu(const DockContextTarget& target) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    if (target.running) {
        AppendMenuW(menu, MF_STRING, kCmdDockActivate, L"切换到窗口");
        AppendMenuW(menu, MF_STRING, kCmdDockClose, L"关闭窗口");
    } else {
        AppendMenuW(menu, MF_STRING, kCmdDockOpen, L"打开");
        AppendMenuW(menu, MF_STRING, kCmdDockUnpin, L"从 Dock 移除");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdOpenSettings, L"设置…");
    AppendMenuW(menu, MF_STRING, kCmdExit, L"退出 Xianer");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    const int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    log::Line(L"Dock: context menu '%ls' -> cmd %d", target.name.c_str(), cmd);
    if (cmd == kCmdDockActivate) {
        if (mirror_) mirror_->Activate(target.id);
    } else if (cmd == kCmdDockClose) {
        if (mirror_) mirror_->Close(target.id);
    } else if (cmd == kCmdDockOpen) {
        if (!target.path.empty()) ShellExecuteW(nullptr, L"open", target.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (cmd == kCmdDockUnpin) {
        RemovePinnedItem(target);
    } else if (cmd == kCmdOpenSettings) {
        ShowSettings();
    }
}

void App::RemovePinnedItem(const DockContextTarget& target) {
    // 设置里为空时 Dock 用的是内置默认项，移除时要先落成显式列表
    std::vector<DockItem> items = settingsData_.dockItems.empty() ? DefaultDockItems() : settingsData_.dockItems;
    const size_t before = items.size();
    items.erase(std::remove_if(items.begin(), items.end(),
                               [&target](const DockItem& it) {
                                   if (!target.path.empty()) return _wcsicmp(it.target.c_str(), target.path.c_str()) == 0;
                                   return _wcsicmp(it.name.c_str(), target.name.c_str()) == 0;
                               }),
                items.end());
    if (items.size() == before) return;
    log::Line(L"Dock: unpin '%ls' (%zu -> %zu)", target.name.c_str(), before, items.size());
    // 列表移空时 Dock 会回退到内置默认项（至少保留「文件资源管理器」），不会出现空 Dock
    SetDockItems(std::move(items));
}

void App::SetDockVisible(bool visible) {
    if (dock_) {
        if (visible) {
            dock_->Show();
        } else {
            dock_->Hide();
        }
        settingsData_.dockVisible = dock_->visible();
    } else {
        settingsData_.dockVisible = visible;
    }
    // Dock 隐藏时停掉镜像线程：不占 UIA 线程、不扫描（静止即静止）
    if (mirror_) {
        if (settingsData_.dockVisible) {
            if (!mirror_->running()) mirror_->Start(hwnd_, kMsgMirrorSnap);
        } else {
            mirror_->Stop();
        }
    }
    // Dock 不可见时不能替代任务栏：把系统任务栏还回来，避免用户没有任务栏可用
    UpdateTaskbarHide();
    MarkSettingsDirty();
    if (panel_) panel_->Refresh();
}

void App::SetHideTaskbar(bool hide) {
    settingsData_.dockHideTaskbar = hide;
    MarkSettingsDirty();
    UpdateTaskbarHide();
    log::Line(L"Taskbar: hide setting -> %ls", hide ? L"on" : L"off");
}

void App::UpdateTaskbarHide() {
    // 生效条件 = 设置开启 && Dock 可见（Dock 没显示时没有替代品，必须还任务栏）
    const bool want = settingsData_.dockHideTaskbar && dock_ && dock_->visible();
    taskbarHide_.SetHidden(want);
}

void App::SetIslandVisible(bool visible) {
    if (island_) {
        if (visible) {
            island_->Show();
        } else {
            island_->Hide();
        }
        settingsData_.islandVisible = island_->visible();
    } else {
        settingsData_.islandVisible = visible;
    }
    MarkSettingsDirty();
}

void App::SetDockSurface(const SurfaceSettings& style) {
    settingsData_.dockSurface = style;
    MarkSettingsDirty();
    if (dock_) dock_->SetSurfaceStyle(style);
    if (panel_) panel_->Refresh();
}

void App::SetIslandSurface(const SurfaceSettings& style) {
    settingsData_.islandSurface = style;
    MarkSettingsDirty();
    if (island_) island_->SetSurfaceStyle(style);
    if (panel_) panel_->Refresh();
}

void App::SetDockMonitor(const std::wstring& device) {
    settingsData_.dockMonitor = device;
    MarkSettingsDirty();
    if (dock_) dock_->SetMonitor(device);
    log::Line(L"Display: dock monitor -> '%ls'", device.empty() ? L"(primary)" : device.c_str());
}

void App::SetIslandMonitor(const std::wstring& device) {
    settingsData_.islandMonitor = device;
    MarkSettingsDirty();
    if (island_) island_->SetMonitor(device);
    log::Line(L"Display: island monitor -> '%ls'", device.empty() ? L"(primary)" : device.c_str());
}

void App::SetDockTrayVisible(bool visible) {
    settingsData_.dockTray = visible;
    MarkSettingsDirty();
    if (mirror_) mirror_->SetTrayEnabled(visible);
    log::Line(L"Dock: tray mirroring %ls", visible ? L"enabled" : L"disabled");
}

void App::SetDockItems(std::vector<DockItem> items) {
    settingsData_.dockItems = std::move(items);
    MarkSettingsDirty();
    if (dock_) dock_->SetItems(settingsData_.dockItems);
    if (panel_) panel_->Refresh();
}

void App::AddDockApp() {
    const auto picked = PickAppFile(hwnd_);
    if (!picked) return;
    std::vector<DockItem> items = settingsData_.dockItems.empty() ? DefaultDockItems() : settingsData_.dockItems;
    if (items.size() >= 64) {
        if (tray_) tray_->Notify(L"羡儿桌面", L"Dock 固定项已达上限（64 个）");
        return;
    }
    DockItem item;
    item.target = *picked;
    item.name = DockDisplayNameFromTarget(*picked);
    items.push_back(std::move(item));
    log::Line(L"Dock: add pinned item '%ls'", picked->c_str());
    SetDockItems(std::move(items));
}

void App::ApplyOnlineWallpaper(const std::wstring& cachePath, const std::wstring& title) {
    (void)title;
    ApplyWallpaperRequest(cachePath, L"online", WallpaperFitFromString(settingsData_.wallpaper.fit));
}

void App::ApplyStartupWallpaper() {
    const WallpaperSettings& wp = settingsData_.wallpaper;
    if ((wp.source != L"local" && wp.source != L"online") || wp.path.empty()) return;
    if (!IsSupportedWallpaperFile(wp.path)) return;

    // 系统里已经是这张壁纸就不重复设置（Windows 自己会记住桌面壁纸）
    wchar_t current[1024]{};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(current), current, 0) && current[0] &&
        CompareStringOrdinal(current, -1, wp.path.c_str(), -1, TRUE) == CSTR_EQUAL) {
        return;
    }
    log::Line(L"Wallpaper: re-applying saved wallpaper '%ls'", wp.path.c_str());
    ApplyWallpaperRequest(wp.path, wp.source, WallpaperFitFromString(wp.fit));
}

void App::ApplyWallpaperRequest(const std::wstring& path, const std::wstring& source, WallpaperFit fit) {
    applyingSource_ = source;
    applyingFit_ = fit;
    wallpaperWorker_.Request(path, fit);
}

void App::OnWallpaperDone() {
    const auto result = wallpaperWorker_.TakeResult();
    if (!result) return;
    if (!result->ok) {
        log::Line(L"Wallpaper: apply failed: %ls", result->message.c_str());
        if (tray_) tray_->Notify(L"羡儿桌面", result->message.c_str());
        if (panel_) panel_->Refresh();
        return;
    }
    settingsData_.wallpaper.source = applyingSource_;
    settingsData_.wallpaper.path = result->path;
    settingsData_.wallpaper.fit = WallpaperFitToString(applyingFit_);
    MarkSettingsDirty();
    if (panel_) panel_->Refresh();
    if (tray_) tray_->Notify(L"羡儿桌面", L"壁纸已更新");
}

void App::PickLocalWallpaper() {
    const auto path = PickImageFile(hwnd_);
    if (!path) return;
    log::Line(L"Wallpaper: picked '%ls'", path->c_str());
    ApplyWallpaperRequest(*path, L"local", WallpaperFitFromString(settingsData_.wallpaper.fit));
}

void App::SetWallpaperFit(WallpaperFit fit) {
    settingsData_.wallpaper.fit = WallpaperFitToString(fit);
    MarkSettingsDirty();
    if (panel_) panel_->Refresh();
    const WallpaperSettings& wp = settingsData_.wallpaper;
    if (wp.path.empty() || !IsSupportedWallpaperFile(wp.path)) return;
    // 已经由系统应用的壁纸也可以只改位置：重新走一次完整流程，同时覆盖「文件被删」的情况
    ApplyWallpaperRequest(wp.path, wp.source, fit);
}

void App::ShowTrayMenu() {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, kCmdOpenLaunchpad, L"打开启动台");
    AppendMenuW(menu, MF_STRING, kCmdOpenSettings, L"打开设置…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdPickWallpaper, L"选择本地壁纸…");
    HMENU fitMenu = CreatePopupMenu();
    const WallpaperFit currentFit = WallpaperFitFromString(settingsData_.wallpaper.fit);
    for (int i = 0; i < static_cast<int>(std::size(kFitOrder)); ++i) {
        UINT flags = MF_STRING;
        if (kFitOrder[i] == currentFit) flags |= MF_CHECKED;
        AppendMenuW(fitMenu, flags, kCmdFitFirst + static_cast<UINT>(i), WallpaperFitLabel(kFitOrder[i]));
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(fitMenu), L"壁纸填充方式");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    if (dock_) {
        AppendMenuW(menu, MF_STRING, kCmdToggleDock, dock_->visible() ? L"隐藏 Dock" : L"显示 Dock");
        AppendMenuW(menu, MF_STRING | (settingsData_.dockTray ? MF_CHECKED : 0), kCmdToggleDockTray, L"托盘区镜像");
        AppendMenuW(menu, MF_STRING | (settingsData_.dockHideTaskbar ? MF_CHECKED : 0), kCmdToggleHideTaskbar,
                    L"隐藏系统任务栏（Dock 代替）");
        if (island_) {
            AppendMenuW(menu, MF_STRING, kCmdToggleIsland,
                        settingsData_.islandVisible ? L"隐藏灵动岛" : L"显示灵动岛");
        }
        // 多显示器：为 Dock 与灵动岛分别选择所在显示器（空串 = 跟随当前主显示器）
        menuMonitors_ = EnumerateMonitors();
        HMENU dockMon = CreatePopupMenu();
        HMENU islandMon = CreatePopupMenu();
        const MonitorInfo effDock = FindMonitor(settingsData_.dockMonitor);
        const MonitorInfo effIsland = FindMonitor(settingsData_.islandMonitor);
        for (size_t i = 0; i < menuMonitors_.size() && i < kMaxMenuMonitors; ++i) {
            const MonitorInfo& m = menuMonitors_[i];
            const std::wstring label = MonitorLabel(m, i);
            UINT dockFlags = MF_STRING;
            UINT islandFlags = MF_STRING;
            if (_wcsicmp(m.device.c_str(), effDock.device.c_str()) == 0) dockFlags |= MF_CHECKED;
            if (_wcsicmp(m.device.c_str(), effIsland.device.c_str()) == 0) islandFlags |= MF_CHECKED;
            AppendMenuW(dockMon, dockFlags, kCmdDockMonitorBase + static_cast<UINT>(i), label.c_str());
            if (island_) AppendMenuW(islandMon, islandFlags, kCmdIslandMonitorBase + static_cast<UINT>(i), label.c_str());
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(dockMon), L"Dock 所在显示器");
        if (island_) {
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(islandMon), L"灵动岛所在显示器");
        } else {
            DestroyMenu(islandMon);
        }
        const std::wstring exe = CurrentExePath();
        const bool autoStart = IsAutoStartEnabled(exe);
        AppendMenuW(menu, MF_STRING | (autoStart ? MF_CHECKED : 0), kCmdAutoStart, L"开机自启");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, kCmdExit, L"退出 Xianer");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void App::Shutdown() {
    // 先把系统任务栏还回来再拆其它资源（无论设置如何：外壳退出后任务栏必须可用）
    taskbarHide_.SetHidden(false);
    panel_.reset();
    launchpad_.reset();
    island_.reset();
    if (mirror_) {
        mirror_->Stop();
        mirror_.reset();
    }
    wallpaperWorker_.Stop();
    FlushSettings();
    settings_.reset();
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
        // explorer 重启后托盘图标会消失，重新挂上；镜像线程丢弃缓存重建；AppBar 重新注册；
        // 被藏起来的系统任务栏也跟着回来了，重新应用隐藏状态
        if (tray_) tray_->Remove();
        EnsureTray();
        if (mirror_) mirror_->RequestRebuild();
        if (dock_) dock_->OnTaskbarCreated();
        taskbarHide_.OnTaskbarRecreated();
        UpdateTaskbarHide();
        return 0;
    }
    if (msg == WM_DISPLAYCHANGE) {
        // 分辨率/显示器变化会把任务栏窗口摆回新屏幕：重新应用一次隐藏
        if (taskbarHide_.hidden()) {
            taskbarHide_.SetHidden(false);
            taskbarHide_.SetHidden(true);
        }
        // 继续走 DefWindowProc，不吞掉消息
    }
    if (msg == kMsgWallpaperDone) {
        OnWallpaperDone();
        return 0;
    }
    if (msg == kMsgMirrorSnap) {
        OnMirrorSnapshot();
        return 0;
    }
    if (msg == kMsgOpenPanel) {
        ShowSettings();
        return 0;
    }
    if (msg == kMsgTestDpi && testHooks_) {
        const auto* req = reinterpret_cast<const TestDpiRequest*>(lp);
        if (req && req->target && req->dpi >= 48) {
            RECT suggested = req->suggested;
            const LRESULT r = SendMessageW(req->target, WM_DPICHANGED,
                                           MAKEWPARAM(static_cast<WORD>(req->dpi), static_cast<WORD>(req->dpi)),
                                           reinterpret_cast<LPARAM>(&suggested));
            log::Line(L"Display: test dpi %u -> %p (0x%llX)", req->dpi, req->target, static_cast<unsigned long long>(r));
        }
        return 0;
    }

    switch (msg) {
        case kMsgTray:
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                ShowTrayMenu();
            } else if (lp == WM_LBUTTONUP) {
                ShowSettings();
            }
            return 0;
        case WM_COMMAND: {
            const UINT cmd = LOWORD(wp);
            if (cmd == kCmdExit) {
                DestroyWindow(hwnd);
                return 0;
            }
            if (cmd == kCmdOpenSettings) {
                ShowSettings();
                return 0;
            }
            if (cmd == kCmdOpenLaunchpad) {
                ShowLaunchpad();
                return 0;
            }
            if (cmd == kCmdToggleDock) {
                if (dock_) SetDockVisible(!dock_->visible());
                return 0;
            }
            if (cmd == kCmdToggleIsland) {
                if (island_) SetIslandVisible(!island_->visible());
                return 0;
            }
            if (cmd == kCmdToggleDockTray) {
                SetDockTrayVisible(!settingsData_.dockTray);
                return 0;
            }
            if (cmd == kCmdToggleHideTaskbar) {
                SetHideTaskbar(!settingsData_.dockHideTaskbar);
                return 0;
            }
            if (cmd == kCmdAutoStart) {
                const std::wstring exe = CurrentExePath();
                const bool want = !IsAutoStartEnabled(exe);
                const bool ok = SetAutoStartEnabled(want, exe);
                log::Line(L"AutoStart: %ls -> %ls", want ? L"enable" : L"disable", ok ? L"ok" : L"failed");
                if (tray_) tray_->Notify(L"羡儿桌面", ok ? (want ? L"已开启开机自启" : L"已关闭开机自启") : L"修改开机自启失败");
                return 0;
            }
            if (cmd == kCmdPickWallpaper) {
                PickLocalWallpaper();
                return 0;
            }
            if (cmd >= kCmdFitFirst && cmd < kCmdFitFirst + std::size(kFitOrder)) {
                SetWallpaperFit(kFitOrder[cmd - kCmdFitFirst]);
                return 0;
            }
            if (cmd >= kCmdDockMonitorBase && cmd < kCmdDockMonitorBase + kMaxMenuMonitors) {
                const size_t i = cmd - kCmdDockMonitorBase;
                if (i >= menuMonitors_.size()) menuMonitors_ = EnumerateMonitors();
                if (i < menuMonitors_.size()) {
                    const MonitorInfo& m = menuMonitors_[i];
                    SetDockMonitor(m.primary ? std::wstring() : m.device);
                }
                return 0;
            }
            if (cmd >= kCmdIslandMonitorBase && cmd < kCmdIslandMonitorBase + kMaxMenuMonitors) {
                const size_t i = cmd - kCmdIslandMonitorBase;
                if (i >= menuMonitors_.size()) menuMonitors_ = EnumerateMonitors();
                if (i < menuMonitors_.size()) {
                    const MonitorInfo& m = menuMonitors_[i];
                    SetIslandMonitor(m.primary ? std::wstring() : m.device);
                }
                return 0;
            }
            break;
        }
        case WM_TIMER:
            if (wp == kSaveTimerId) {
                FlushSettings();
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
    log::Line(L"Xianer %ls starting", APP_VERSION_W);
    App app(hinst);
    return app.Run(showCmd);
}

}  // namespace xs
