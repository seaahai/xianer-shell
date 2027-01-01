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
#include "services/window_focus.h"
#include "shell/dock_preview.h"
#include "shell/island_window.h"
#include "shell/launchpad_window.h"
#include "shell/panel_window.h"
#include "shell/tray_panel.h"
#include "shell/spectrum_widget.h"

namespace xs {
namespace {

constexpr wchar_t kWindowClass[] = L"XianerShell.Host";
constexpr wchar_t kMutexName[] = L"Local\\XianerShell.SingleInstance.v1";
constexpr UINT kMsgTray = WM_APP + 1;
constexpr UINT kMsgWallpaperDone = WM_APP + 2;
constexpr UINT kMsgMirrorSnap = WM_APP + 4;
constexpr UINT kMsgOpenPanel = WM_APP + 5;  // 第二个实例（如点击桌面快捷方式）请求已有实例打开面板
constexpr UINT kMsgQuickState = WM_APP + 6;  // 控制中心后台控件状态变化（Wi-Fi/蓝牙/音量/亮度）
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
constexpr UINT kCmdSpectrumZoomIn = 1040;
constexpr UINT kCmdSpectrumZoomOut = 1041;
constexpr UINT kCmdSpectrumReset = 1042;
constexpr UINT kCmdSpectrumTransparent = 1043;
constexpr UINT kCmdSpectrumHide = 1044;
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
constexpr UINT_PTR kRotateTimerId = 2;  // 本地壁纸轮播
constexpr size_t kMaxImportNameTries = 99;

std::wstring BaseNameOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

// 控制中心已内嵌 Wi-Fi / 蓝牙 / 音量开关与隐藏图标网格：系统托盘里这几种旧按钮不再重复列进上拉框底部
bool IsControlCenterReplacedTrayButton(const TrayItem& it) {
    if (it.name.find(L"隐藏") != std::wstring::npos) return true;  // 显示隐藏的图标
    auto starts = [&](const wchar_t* p) { return it.name.rfind(p, 0) == 0; };
    if (starts(L"网络") || starts(L"Network") || starts(L"Wi-Fi") || starts(L"WLAN")) return true;
    if (starts(L"音量") || starts(L"Volume") || starts(L"扬声器") || starts(L"Speakers")) return true;
    return false;
}

bool PathEquals(const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) == 0; }

// path 是否位于 dir 目录之下（忽略大小写，要求目录边界一致）
bool IsUnderDir(const std::wstring& path, const std::wstring& dir) {
    if (dir.empty() || path.size() <= dir.size()) return false;
    if (CompareStringOrdinal(path.c_str(), static_cast<int>(dir.size()), dir.c_str(), static_cast<int>(dir.size()),
                             TRUE) != CSTR_EQUAL) {
        return false;
    }
    return path[dir.size()] == L'\\' || path[dir.size()] == L'/';
}

// 文件名主干清洗（在线导入用壁纸标题当文件名）：去掉路径分隔符与 Windows 不允许的字符，去头尾空格/点，限长
std::wstring SafeFileStem(const std::wstring& value) {
    std::wstring out;
    for (const wchar_t c : value) {
        if (c < 0x20 || c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' ||
            c == L'>' || c == L'|') {
            continue;
        }
        out.push_back(c);
    }
    size_t begin = 0;
    while (begin < out.size() && (out[begin] == L' ' || out[begin] == L'.')) ++begin;
    size_t end = out.size();
    while (end > begin && (out[end - 1] == L' ' || out[end - 1] == L'.')) --end;
    out = out.substr(begin, end - begin);
    if (out.size() > 60) out.resize(60);
    return out;
}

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
            dock_->SetFloating(settingsData_.dockFloating);
            if (settingsData_.dockVisible) dock_->Show();
            mirror_ = std::make_unique<TaskbarMirror>();
            preview_ = std::make_unique<DockPreviewWindow>(hinst_);
            preview_->SetActivateHandler([this](HWND target) {
                if (!target || !IsWindow(target)) return;
                log::Line(L"Preview: activate hwnd %p", static_cast<void*>(target));
                if (mirror_) {
                    wchar_t id[32]{};
                    swprintf_s(id, L"hwnd:%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(target)));
                    mirror_->Activate(id);
                }
            });
            preview_->SetHiddenHandler([this]() {
                if (dock_) dock_->OnPreviewHidden();
            });
            preview_->SetPeekHandler([this](bool active) {
                if (dock_) dock_->SetPeekActive(active);
            });
            trayPanel_ = std::make_unique<TrayPanelWindow>(hinst_);
            trayPanel_->SetActivateHandler([this](const std::wstring& id) {
                if (mirror_) mirror_->ActivateTray(id);
            });
            trayPanel_->SetContextMenuHandler([this](const std::wstring& id) {
                if (mirror_) mirror_->TrayContextMenu(id);
            });
            trayPanel_->SetHiddenHandler([this]() {
                if (dock_) dock_->SetTrayPanelOpen(false);
                // 不再在面板收起后触发隐藏图标重抓：抓取要临时打开系统溢出浮层，会在右下角突然弹出东西
            });
            // 控制中心内嵌控件：Wi-Fi/蓝牙/静音开关、音量/亮度滑杆、隐藏托盘图标
            quick_ = std::make_unique<QuickControls>();
            quick_->Start(hwnd_, kMsgQuickState);
            trayPanel_->SetQuickState(QuickState{});
            trayPanel_->SetToggleHandler([this](int ctl, bool on) {
                if (!quick_) return;
                if (ctl == 0) {
                    quick_->SetWifiEnabled(on);
                } else if (ctl == 1) {
                    quick_->SetBluetoothEnabled(on);
                } else if (ctl == 2) {
                    quick_->SetMuted(on);
                }
            });
            trayPanel_->SetSliderHandler([this](int ctl, int pct) {
                if (!quick_) return;
                QuickState st;
                if (!quick_->Snapshot(&st)) return;
                if (ctl == 0) {
                    quick_->SetVolume(std::clamp(pct, 0, 100) / 100.0f);
                } else if (ctl == 1) {
                    quick_->SetBrightness(pct * std::max(1, st.brightnessMax) / 100);
                }
            });
            trayPanel_->SetHiddenIconHandler([this](size_t index, const std::wstring& name) {
                log::Line(L"App: hidden tray icon '%ls' [%zu]", name.c_str(), index);
                if (trayPanel_) trayPanel_->Hide();
                if (mirror_) mirror_->ActivateHiddenTray(index, name);
            });
            trayPanel_->SetHiddenIconContextHandler([this](size_t index, const std::wstring& name) {
                log::Line(L"App: hidden tray icon context menu '%ls' [%zu]", name.c_str(), index);
                if (trayPanel_) trayPanel_->Hide();
                if (mirror_) mirror_->ContextMenuHiddenTray(index, name);
            });
            dock_->SetRunningActivateHandler([this](const std::wstring& id) {
                if (mirror_) mirror_->Activate(id);
            });
            dock_->SetPinnedActivateHandler([this](const std::wstring& path) { ActivateOrLaunchPinned(path); });
            dock_->SetPreviewHandlers(
                [this](const DockPreviewTarget& t, const RECT& anchor) { ShowDockPreview(t, anchor); },
                [this]() {
                    if (preview_) preview_->Hide();
                });
            dock_->SetTrayToggleHandler([this](const RECT& anchor) { ToggleTrayPanel(anchor); });
            dock_->SetContextMenuHandler([this](const DockContextTarget& t) { ShowDockContextMenu(t); });
            dock_->SetDropHandler([this](std::vector<std::wstring> paths) { AddPinnedPaths(paths); });
            // 最左 9 宫格按钮：打开/关闭启动台；右侧 Windows logo 按钮：打开系统开始菜单
            dock_->SetStartHandler([this]() { ToggleLaunchpad(); });
            dock_->SetStartMenuHandler([this]() {
                if (!mirror_) return;
                // 浮层互斥：开始菜单 / 启动台 / 右侧上拉框同时只留一个，打开一个先收起另外两个
                if (launchpad_ && launchpad_->visible()) launchpad_->Hide();
                if (trayPanel_ && trayPanel_->visible()) trayPanel_->Hide();
                RECT bar{};
                const bool hasBar = dock_ && dock_->visible() && dock_->barScreenRect(&bar);
                mirror_->OpenStartMenu(hasBar ? &bar : nullptr);
            });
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
        spectrumWidget_ = std::make_unique<SpectrumWidget>(hinst_);
        if (spectrumWidget_->Create()) {
            spectrumWidget_->SetMonitor(settingsData_.islandMonitor);
            spectrumWidget_->SetStyle(settingsData_.spectrum);
            spectrumWidget_->SetStyleChangedHandler([this](const SpectrumWidgetSettings& style) {
                SetSpectrumWidgetStyle(style);
            });
            spectrumWidget_->SetContextMenuHandler([this](POINT pt) { ShowSpectrumWidgetMenu(pt); });
            if (settingsData_.spectrumWidget) spectrumWidget_->Show();
        } else {
            log::Line(L"Spectrum widget unavailable; continuing without it.");
            spectrumWidget_.reset();
        }
        InitPanel();
        ApplyStartupWallpaper();
        UpdateRotateTimer();
        // “Dock 代替任务栏”：先修复上次异常退出遗留的屏幕外/隐藏任务栏，再按设置与 Dock 状态应用
        taskbarHide_.RecoverIfNeeded();
        UpdateTaskbarHide();
        // 桌面图标：先恢复上次异常退出遗留的隐藏状态，再按设置应用
        desktopIcons_.RecoverIfNeeded();
        desktopIcons_.SetMode(DesktopIconsModeFromName(settingsData_.desktopIcons));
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
    actions.setDockFloating = [this](bool floating) { SetDockFloating(floating); };
    actions.setTaskbarHideMode = [this](bool autoHide) {
        SetTaskbarHideMode(autoHide ? TaskbarHideMode::Auto : TaskbarHideMode::Full);
    };
    actions.setDesktopIcons = [this](int mode) {
        SetDesktopIconsMode(static_cast<DesktopIconsMode>(std::clamp(mode, 0, 2)));
    };
    actions.setDockTrayVisible = [this](bool visible) { SetDockTrayVisible(visible); };
    actions.setIslandVisible = [this](bool visible) { SetIslandVisible(visible); };
    actions.setSpectrumWidget = [this](bool visible) { SetSpectrumWidget(visible); };
    actions.setSpectrumWidgetStyle = [this](const SpectrumWidgetSettings& style) {
        SetSpectrumWidgetStyle(style);
    };
    actions.setDockItems = [this](std::vector<DockItem> items) { SetDockItems(std::move(items)); };
    actions.setDockSurface = [this](const SurfaceSettings& style) { SetDockSurface(style); };
    actions.setIslandSurface = [this](const SurfaceSettings& style) { SetIslandSurface(style); };
    actions.setWallpaperFit = [this](WallpaperFit fit) { SetWallpaperFit(fit); };
    actions.pickLocalWallpaper = [this]() { ImportLocalWallpapers(); };
    actions.applyLocalWallpaper = [this](const std::wstring& path) { ApplyLocalWallpaper(path); };
    actions.removeLocalWallpaper = [this](const std::wstring& path) { RemoveLocalWallpaper(path); };
    actions.setLocalRotate = [this](bool on, int minutes) { SetLocalRotate(on, minutes); };
    actions.applyOnlineWallpaper = [this](const std::wstring& path, const std::wstring& title) {
        ApplyOnlineWallpaper(path, title);
    };
    actions.importOnlineWallpaper = [this](const std::wstring& path, const std::wstring& title) {
        ImportOnlineWallpaper(path, title);
    };
    actions.accountChanged = [this]() {
        MarkSettingsDirty();
        if (panel_) panel_->Refresh();
    };
    panel_ = std::make_unique<PanelWindow>(hinst_, &settingsData_, std::move(actions));
    launchpad_ = std::make_unique<LaunchpadWindow>(hinst_);
}

void App::ShowLaunchpad() {
    if (!launchpad_) return;
    // 浮层互斥：启动台与开始菜单 / 右侧上拉框同时只留一个，先收起另外两个
    if (trayPanel_ && trayPanel_->visible()) trayPanel_->Hide();
    if (mirror_) mirror_->CloseStartMenu();
    RECT bar{};
    const bool hasBar = dock_ && dock_->visible() && dock_->barScreenRect(&bar);
    launchpad_->Show(hasBar ? &bar : nullptr);
}

void App::ToggleLaunchpad() {
    if (!launchpad_) return;
    if (launchpad_->visible()) {
        launchpad_->Hide();
    } else {
        ShowLaunchpad();
    }
}

void App::ActivateOrLaunchPinned(const std::wstring& path) {
    // 与任务栏一致：应用已有顶层窗口就切换过去（最小化的还原、前台的最小化），没有窗口才启动新实例
    const std::wstring exe = LaunchExePath(path);
    if (!exe.empty()) {
        const HWND existing = FindTopLevelWindowForExe(exe);
        if (existing && mirror_) {
            wchar_t id[32]{};
            swprintf_s(id, L"hwnd:%llX", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(existing)));
            log::Line(L"Dock: pinned '%ls' -> switch to existing hwnd %p", path.c_str(), static_cast<void*>(existing));
            mirror_->Activate(id);
            return;
        }
    }
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    log::Line(L"Dock: pinned '%ls' -> launch (%lld)", path.c_str(), static_cast<long long>(reinterpret_cast<INT_PTR>(r)));
}

void App::ShowDockPreview(const DockPreviewTarget& target, const RECT& anchor) {
    if (!preview_) return;
    const std::wstring iconSource = target.running ? target.iconSource : LaunchExePath(target.path);
    const std::vector<HWND> wins = FindPreviewWindows(target.running ? target.id : L"", iconSource, target.name);
    if (wins.empty()) {
        log::Line(L"Dock: preview '%ls' -> no windows", target.name.c_str());
        if (dock_) dock_->OnPreviewHidden();
        return;
    }
    log::Line(L"Dock: preview '%ls' -> %zu window(s)", target.name.c_str(), wins.size());
    preview_->ShowFor(target.name, wins, anchor);
    if (!preview_->visible() && dock_) dock_->OnPreviewHidden();
}

void App::ToggleTrayPanel(const RECT& anchor) {
    if (!trayPanel_) return;
    if (trayPanel_->visible()) {
        trayPanel_->Hide();
        return;
    }
    // 浮层互斥：右侧上拉框与启动台 / 开始菜单同时只留一个，先收起另外两个
    if (launchpad_ && launchpad_->visible()) launchpad_->Hide();
    if (mirror_) mirror_->CloseStartMenu();
    // 打开前先刷新控件状态（隐藏托盘图标用后台缓存：在面板收起时抓取，打开时不抓，避免浮层抢前台）
    if (quick_) {
        quick_->RequestRefresh();
        QuickState st;
        if (quick_->Snapshot(&st)) trayPanel_->SetQuickState(st);
    }
    trayPanel_->ShowAnchored(anchor);
    if (dock_) dock_->SetTrayPanelOpen(trayPanel_->visible());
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
    if (trayPanel_) {
        std::vector<TrayPanelItem> panelItems;
        panelItems.reserve(snap.tray.size());
        for (const auto& it : snap.tray) {
            if (IsControlCenterReplacedTrayButton(it)) continue;  // 已由内嵌控件/隐藏图标网格替代
            TrayPanelItem p;
            p.id = it.id;
            p.name = it.name;
            p.glyph = it.glyph;
            p.iconSource = it.iconSource;
            panelItems.push_back(std::move(p));
        }
        trayPanel_->SetItems(std::move(panelItems));
        std::vector<TrayHiddenIcon> hidden;
        hidden.reserve(snap.hidden.size());
        for (const auto& it : snap.hidden) {
            TrayHiddenIcon h;
            h.name = it.name;
            h.w = it.w;
            h.h = it.h;
            h.pixels = it.bgra;
            hidden.push_back(std::move(h));
        }
        trayPanel_->SetHiddenIcons(std::move(hidden));
    }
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
    if (!settingsData_.dockVisible) {
        if (trayPanel_) trayPanel_->Hide();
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
    if (panel_) panel_->Refresh();
}

void App::SetDockFloating(bool floating) {
    settingsData_.dockFloating = floating;
    MarkSettingsDirty();
    if (dock_) dock_->SetFloating(floating);
    UpdateTaskbarHide();
    log::Line(L"Dock: floating setting -> %ls", floating ? L"on" : L"off");
    if (panel_) panel_->Refresh();
}

void App::UpdateTaskbarHide() {
    // 生效条件 = 设置开启 && Dock 可见（Dock 没显示时没有替代品，必须还任务栏）
    const bool want = settingsData_.dockHideTaskbar && dock_ && dock_->visible();
    const TaskbarHideMode mode = settingsData_.taskbarHideMode == L"auto" ? TaskbarHideMode::Auto : TaskbarHideMode::Full;
    taskbarHide_.SetHidden(want, mode);
    // 任务栏隐藏后它仍占着工作区：通知 Dock 忽略该占位、直接贴到显示器底边（自动下移）
    if (dock_) dock_->SetTaskbarHidden(want);
    // 浮动显示：Dock 不占工作区；但隐藏后的系统任务栏仍占着底部一条，把工作区临时扩展到屏幕底边，
    // 最大化的窗口就能铺到屏幕最下面
    taskbarHide_.SetFullWorkArea(want && settingsData_.dockFloating);
}

void App::SetTaskbarHideMode(TaskbarHideMode mode) {
    settingsData_.taskbarHideMode = (mode == TaskbarHideMode::Auto) ? L"auto" : L"full";
    MarkSettingsDirty();
    UpdateTaskbarHide();
    log::Line(L"Taskbar: hide mode -> %ls", settingsData_.taskbarHideMode.c_str());
    if (panel_) panel_->Refresh();
}

void App::SetDesktopIconsMode(DesktopIconsMode mode) {
    settingsData_.desktopIcons = DesktopIconsModeName(mode);
    desktopIcons_.SetMode(mode);
    MarkSettingsDirty();
    log::Line(L"DesktopIcons: setting -> %ls", settingsData_.desktopIcons.c_str());
    if (panel_) panel_->Refresh();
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

void App::SetSpectrumWidget(bool visible) {
    settingsData_.spectrumWidget = visible;
    MarkSettingsDirty();
    if (spectrumWidget_) {
        if (visible) {
            spectrumWidget_->Show();
        } else {
            spectrumWidget_->Hide();
        }
    }
    log::Line(L"Spectrum: desktop widget %ls", visible ? L"on" : L"off");
    if (panel_) panel_->Refresh();
}

void App::SetSpectrumWidgetStyle(const SpectrumWidgetSettings& style) {
    if (style.opacity == settingsData_.spectrum.opacity && style.offsetX == settingsData_.spectrum.offsetX &&
        style.offsetY == settingsData_.spectrum.offsetY && style.scale == settingsData_.spectrum.scale) {
        return;
    }
    settingsData_.spectrum = style;
    MarkSettingsDirty();
    if (spectrumWidget_) spectrumWidget_->SetStyle(style);
    log::Line(L"Spectrum: style opacity %d offset %d,%d scale %d", style.opacity, style.offsetX, style.offsetY,
              style.scale);
    if (panel_) panel_->Refresh();
}

void App::ShowSpectrumWidgetMenu(POINT pt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    SpectrumWidgetSettings st = settingsData_.spectrum;
    AppendMenuW(menu, MF_STRING, kCmdSpectrumZoomIn, L"放大");
    AppendMenuW(menu, MF_STRING, kCmdSpectrumZoomOut, L"缩小");
    AppendMenuW(menu, MF_STRING, kCmdSpectrumReset, L"重置大小与位置");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (st.opacity == 0 ? MF_CHECKED : 0), kCmdSpectrumTransparent, L"透明背景");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdOpenSettings, L"打开设置…");
    AppendMenuW(menu, MF_STRING, kCmdSpectrumHide, L"隐藏频谱组件");

    SetForegroundWindow(hwnd_);
    const int cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
    log::Line(L"Spectrum: context menu -> cmd %d", cmd);

    if (cmd == kCmdSpectrumZoomIn) {
        st.scale = std::min(kSpectrumScaleMax, st.scale + 10);
        SetSpectrumWidgetStyle(st);
    } else if (cmd == kCmdSpectrumZoomOut) {
        st.scale = std::max(kSpectrumScaleMin, st.scale - 10);
        SetSpectrumWidgetStyle(st);
    } else if (cmd == kCmdSpectrumReset) {
        st.scale = 100;
        st.offsetX = 0;
        st.offsetY = 0;
        SetSpectrumWidgetStyle(st);
    } else if (cmd == kCmdSpectrumTransparent) {
        st.opacity = st.opacity == 0 ? 60 : 0;
        SetSpectrumWidgetStyle(st);
    } else if (cmd == kCmdOpenSettings) {
        ShowSettings();
    } else if (cmd == kCmdSpectrumHide) {
        SetSpectrumWidget(false);
    }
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
    if (spectrumWidget_) spectrumWidget_->SetMonitor(device);
    log::Line(L"Display: island monitor -> '%ls'", device.empty() ? L"(primary)" : device.c_str());
}

void App::SetDockTrayVisible(bool visible) {
    settingsData_.dockTray = visible;
    MarkSettingsDirty();
    if (mirror_) mirror_->SetTrayEnabled(visible);
    if (!visible && trayPanel_) trayPanel_->Hide();
    log::Line(L"Dock: tray mirroring %ls", visible ? L"enabled" : L"disabled");
}

void App::SetDockItems(std::vector<DockItem> items) {
    settingsData_.dockItems = std::move(items);
    MarkSettingsDirty();
    if (dock_) dock_->SetItems(settingsData_.dockItems);
    if (panel_) panel_->Refresh();
}

void App::AddPinnedPaths(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    // 设置里为空时 Dock 用的是内置默认项：先落成显式列表再加
    std::vector<DockItem> items = settingsData_.dockItems.empty() ? DefaultDockItems() : settingsData_.dockItems;
    std::wstring lastName;
    bool hitLimit = false;
    const int added = AppendPinnedPaths(items, paths, &lastName, &hitLimit);
    if (hitLimit && tray_) tray_->Notify(L"Xianer", L"Dock 固定项已达上限（64 个）");
    if (added == 0) return;
    log::Line(L"Dock: dragged pin %d item(s), last '%ls'", added, lastName.c_str());
    SetDockItems(std::move(items));
    if (tray_) {
        const std::wstring msg = added == 1 ? (L"已固定到 Dock：" + lastName)
                                            : (L"已固定 " + std::to_wstring(added) + L" 项到 Dock");
        tray_->Notify(L"Xianer", msg.c_str());
    }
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
    // 从列表里移除当前壁纸时先切到别的，切换成功后旧副本就可以删了
    if (!pendingRemoveFile_.empty()) {
        if (!PathEquals(pendingRemoveFile_, result->path)) DeleteFileW(pendingRemoveFile_.c_str());
        pendingRemoveFile_.clear();
    }
    if (panel_) panel_->Refresh();
    if (tray_) tray_->Notify(L"羡儿桌面", L"壁纸已更新");
}

// 本地壁纸 = 导入制：选中的图片复制一份进壁纸库（%LOCALAPPDATA%\XianerShell\wallpapers\local），
// 之后在面板「本地壁纸」列表里点击切换、右上角 × 移除，由「壁纸轮播」定时自动换下一张。
// 把一张图片复制进本地壁纸库并加入 wallpaper.local：同名同大小视为同一张（复用已有副本），
// 同名不同图依次尝试 "name (2).ext"…。preferStem 非空时用它当文件名主干（在线导入用壁纸标题）。
// 返回库内路径（失败为空）；added：true = 新加入列表，false = 列表里本来就有该副本。
std::wstring App::AddLocalWallpaperCopy(const std::wstring& src, const std::wstring& preferStem, bool* added) {
    if (added) *added = false;
    if (!IsSupportedWallpaperFile(src)) return {};
    const std::wstring dir = LocalWallpaperDir();
    if (dir.empty()) return {};

    WIN32_FILE_ATTRIBUTE_DATA srcInfo{};
    if (!GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &srcInfo)) return {};
    const auto sizeOf = [](const WIN32_FILE_ATTRIBUTE_DATA& d) {
        return (static_cast<ULONGLONG>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    };

    const std::wstring name = BaseNameOf(src);
    const size_t dot = name.find_last_of(L'.');
    const std::wstring ext = dot == std::wstring::npos ? std::wstring() : name.substr(dot);
    std::wstring stem = SafeFileStem(preferStem);
    if (stem.empty()) stem = dot == std::wstring::npos ? name : name.substr(0, dot);

    auto& list = settingsData_.wallpaper.localList;
    for (size_t k = 1; k <= kMaxImportNameTries; ++k) {
        const std::wstring candidate =
            dir + L"\\" + stem + (k == 1 ? std::wstring() : L" (" + std::to_wstring(k) + L")") + ext;
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (GetFileAttributesExW(candidate.c_str(), GetFileExInfoStandard, &info)) {
            if (sizeOf(info) != sizeOf(srcInfo)) continue;
        } else if (!CopyFileW(src.c_str(), candidate.c_str(), TRUE)) {
            continue;
        }
        const bool known = std::any_of(list.begin(), list.end(),
                                       [&](const std::wstring& p) { return PathEquals(p, candidate); });
        if (!known) {
            list.push_back(candidate);
            if (added) *added = true;
        }
        return candidate;
    }
    return {};
}

void App::ImportLocalWallpapers() {
    const std::vector<std::wstring> picked = PickImageFiles(hwnd_);
    if (picked.empty()) return;

    if (LocalWallpaperDir().empty()) {
        log::Line(L"Wallpaper: local library dir unavailable");
        if (tray_) tray_->Notify(L"Xianer", L"无法创建本地壁纸目录");
        return;
    }

    auto& list = settingsData_.wallpaper.localList;
    std::vector<std::wstring> added;
    int skipped = 0;
    for (const std::wstring& src : picked) {
        if (list.size() >= kLocalWallpaperMax) {
            ++skipped;
            continue;
        }
        bool isNew = false;
        const std::wstring dst = AddLocalWallpaperCopy(src, std::wstring(), &isNew);
        if (dst.empty()) {
            ++skipped;
            continue;
        }
        if (isNew) added.push_back(dst);
    }

    if (added.empty()) {
        if (tray_) tray_->Notify(L"Xianer", skipped > 0 ? L"没有导入新壁纸" : L"这些壁纸已经在列表里了");
        if (panel_) panel_->Refresh();
        return;
    }
    MarkSettingsDirty();
    UpdateRotateTimer();
    if (panel_) panel_->Refresh();
    log::Line(L"Wallpaper: imported %zu local wallpaper(s), %d skipped, list now %zu", added.size(), skipped,
              list.size());
    // 之前没有设置过壁纸：把刚导入的第一张直接设为壁纸
    if (settingsData_.wallpaper.source == L"none" || settingsData_.wallpaper.path.empty()) {
        ApplyLocalWallpaper(added.front());
    }
    if (tray_) {
        wchar_t msg[96]{};
        _snwprintf_s(msg, _countof(msg), _TRUNCATE, L"已导入 %zu 张本地壁纸", added.size());
        tray_->Notify(L"Xianer", msg);
    }
}

// 在线壁纸详情「导入到本地」：把刚下载到缓存的原图复制进本地壁纸库（文件名用壁纸标题），
// 之后就在「本地壁纸」列表里，可设为壁纸、参与轮播。每日导入次数由网站接口扣减（普通 3 次 / 会员 30 次）。
void App::ImportOnlineWallpaper(const std::wstring& cachePath, const std::wstring& title) {
    auto& list = settingsData_.wallpaper.localList;
    if (list.size() >= kLocalWallpaperMax) {
        if (tray_) tray_->Notify(L"Xianer", L"本地壁纸库已满，请先移除一些再导入");
        if (panel_) panel_->Refresh();
        return;
    }
    bool isNew = false;
    const std::wstring dst = AddLocalWallpaperCopy(cachePath, title, &isNew);
    if (dst.empty()) {
        log::Line(L"Wallpaper: import online '%ls' failed", cachePath.c_str());
        if (tray_) tray_->Notify(L"Xianer", L"导入本地壁纸失败");
        if (panel_) panel_->Refresh();
        return;
    }
    MarkSettingsDirty();
    UpdateRotateTimer();
    if (panel_) panel_->Refresh();
    log::Line(L"Wallpaper: imported online wallpaper '%ls' -> '%ls' (%ls, list now %zu)", title.c_str(), dst.c_str(),
              isNew ? L"new" : L"existing", list.size());
    if (settingsData_.wallpaper.source == L"none" || settingsData_.wallpaper.path.empty()) {
        ApplyLocalWallpaper(dst);
    }
    if (tray_) tray_->Notify(L"Xianer", L"已导入到本地壁纸库");
}

void App::ApplyLocalWallpaper(const std::wstring& path) {
    if (path.empty() || !IsSupportedWallpaperFile(path) ||
        GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        if (tray_) tray_->Notify(L"Xianer", L"这张本地壁纸的文件已经不存在");
        if (panel_) panel_->Refresh();
        return;
    }
    log::Line(L"Wallpaper: apply local '%ls'", path.c_str());
    ApplyWallpaperRequest(path, L"local", WallpaperFitFromString(settingsData_.wallpaper.fit));
}

void App::RemoveLocalWallpaper(const std::wstring& path) {
    WallpaperSettings& wp = settingsData_.wallpaper;
    const auto it = std::find_if(wp.localList.begin(), wp.localList.end(),
                                 [&](const std::wstring& p) { return PathEquals(p, path); });
    if (it == wp.localList.end()) return;
    const std::wstring removed = *it;
    wp.localList.erase(it);

    const bool isCurrent = (wp.source == L"local" && PathEquals(wp.path, removed));
    const std::wstring dir = LocalWallpaperDir();
    const bool ownedCopy = IsUnderDir(removed, dir);
    if (isCurrent && !wp.localList.empty()) {
        // 换到列表里下一张；切换成功后旧副本再删
        ApplyWallpaperRequest(wp.localList.front(), L"local", WallpaperFitFromString(wp.fit));
        if (ownedCopy) pendingRemoveFile_ = removed;
    } else if (!isCurrent) {
        if (ownedCopy) DeleteFileW(removed.c_str());
    }
    // isCurrent 且列表已空：保持当前桌面壁纸不动，文件也保留
    MarkSettingsDirty();
    UpdateRotateTimer();
    if (panel_) panel_->Refresh();
    log::Line(L"Wallpaper: removed local wallpaper '%ls' (%zu left)%ls", removed.c_str(), wp.localList.size(),
              isCurrent ? L" [was current]" : L"");
}

void App::SetLocalRotate(bool enabled, int minutes) {
    const int m = std::clamp(minutes, kWallpaperRotateMinMinutes, kWallpaperRotateMaxMinutes);
    settingsData_.wallpaper.rotate = enabled;
    settingsData_.wallpaper.rotateMinutes = m;
    MarkSettingsDirty();
    UpdateRotateTimer();
    if (panel_) panel_->Refresh();
    log::Line(L"Wallpaper: rotate %ls, every %d min, %zu local wallpaper(s)", enabled ? L"on" : L"off", m,
              settingsData_.wallpaper.localList.size());
}

void App::UpdateRotateTimer() {
    if (hwnd_) KillTimer(hwnd_, kRotateTimerId);
    rotateTimer_ = 0;
    if (!hwnd_) return;
    const WallpaperSettings& wp = settingsData_.wallpaper;
    if (!wp.rotate || wp.localList.size() < 2) return;
    const UINT ms = static_cast<UINT>(
                        std::clamp(wp.rotateMinutes, kWallpaperRotateMinMinutes, kWallpaperRotateMaxMinutes)) *
                    60000u;
    rotateTimer_ = SetTimer(hwnd_, kRotateTimerId, ms, nullptr);
    if (rotateTimer_ == 0) log::Line(L"Wallpaper: rotate timer failed: %lu", GetLastError());
}

void App::RotateLocalWallpaper() {
    const WallpaperSettings& wp = settingsData_.wallpaper;
    const auto& list = wp.localList;
    if (!wp.rotate || list.size() < 2) return;
    size_t cur = list.size();
    if (wp.source == L"local") {
        for (size_t i = 0; i < list.size(); ++i) {
            if (PathEquals(list[i], wp.path)) {
                cur = i;
                break;
            }
        }
    }
    // 从当前壁纸的下一张开始，跳过文件已被删掉的
    for (size_t step = 1; step <= list.size(); ++step) {
        const size_t idx = (cur == list.size()) ? (step - 1) : (cur + step) % list.size();
        if (GetFileAttributesW(list[idx].c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        log::Line(L"Wallpaper: rotate -> '%ls' (%zu/%zu)", list[idx].c_str(), idx + 1, list.size());
        ApplyWallpaperRequest(list[idx], L"local", WallpaperFitFromString(wp.fit));
        return;
    }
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
    AppendMenuW(menu, MF_STRING, kCmdPickWallpaper, L"导入本地壁纸…");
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
    // 先把系统任务栏还回来（可见）、桌面图标恢复显示，再拆其它资源
    taskbarHide_.RestoreAll();
    desktopIcons_.Shutdown();
    panel_.reset();
    launchpad_.reset();
    spectrumWidget_.reset();
    island_.reset();
    if (quick_) {
        quick_->Stop();
        quick_.reset();
    }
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
        desktopIcons_.OnExplorerRestarted();
        return 0;
    }
    if (msg == WM_DISPLAYCHANGE) {
        // 分辨率/显示器变化会把任务栏窗口摆回新屏幕：重新应用隐藏
        if (taskbarHide_.hidden() || settingsData_.dockHideTaskbar) {
            taskbarHide_.Reapply();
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
    if (msg == kMsgQuickState) {
        if (quick_ && trayPanel_) {
            QuickState st;
            if (quick_->Snapshot(&st)) trayPanel_->SetQuickState(st);
        }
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
                ImportLocalWallpapers();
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
            if (wp == kRotateTimerId) {
                RotateLocalWallpaper();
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
