# Xianer

A lightweight, GPU-composited Windows desktop shell — Dock, Dynamic Island, widgets, audio spectrum and a wallpaper client. Built with C++20 and Win32, **no WebView2, no Node, no Electron, no bundled media player**.

> 一个轻量、纯 GPU 合成的 Windows 桌面外壳：Dock、灵动岛、桌面组件、音频频谱与壁纸库。C++20 + Win32，单进程、单文件、零外部运行时。目标是在更少功能的前提下，比同类产品更流畅、更省内存。

## Status

**M0–M5 done — v0.1.0 release ready.** The repository builds a single-process Win32 host with a single-instance guard, a tray icon and a GPU-composited dock: a `WS_EX_NOREDIRECTIONBITMAP` window holding one DirectComposition visual per element (glass bar, one surface per icon tile, a separator line between sections), each an `IDXGISwapChain1` drawn with Direct2D. App icons are extracted off the UI thread through `IShellItemImageFactory` on a persistent STA worker with a token-based job queue and rasterized once; hovering magnifies icons in a wave by changing only compositor transforms (no re-rasterization), and the animation timer stops as soon as the motion settles.

A JSON settings store (`%LOCALAPPDATA%\XianerShell\settings.json`; atomic replace, corrupt-file backup, 300 ms debounced save) persists Dock visibility, pinned items, the wallpaper and cached account info; the Dock falls back to built-in defaults when `dock.items` is empty. A DirectWrite text layer and the panel (`XianerShell.Panel`) — the desktop client of xianer.vip — drive everything else: a free-resizable, maximizable, **non-topmost** window (default size `min(1240×780 logical, work area/scale − 120)`, minimum 880×580 logical; the standard frame is removed with `WM_NCCALCSIZE` and edge-resizing/maximizing are implemented via `WM_NCHITTEST`/`WM_GETMINMAXINFO`, double-click on the title bar toggles maximize) with a minimal top bar (borderless text tabs, borderless 登录, borderless search with the magnifier on the right as the submit button, and minimize / maximize / close at the top right) and four tabs — **首页** (opens straight into a full-window hero carousel: slides are whatever the site admin picked under 设置 → 桌面端轮播, served by `/wallpapers?featured=1`, defaulting to 12 when nothing is configured; the slide count and dots follow the configured count, with original-image prefetch, 5 s auto-advance, prev/next arrows, per-slide semi-transparent 「设为壁纸」 through `IDesktopWallpaper`, and only a small `#id-xianer.vip` caption at the bottom), **在线壁纸** (the website's 4-column 16:10 cover grid with no titles, scrims or sort bars, paging and server-side keyword search; clicking a card opens an in-panel wallpaper detail modal with a large preview, 设为壁纸, 导入到本地 and 下载 4K 原图 — 导入到本地 copies the image into the local wallpaper library through the site's `POST /wallpapers/import` endpoint (counted separately per day: 3 for regular users, 30 for VIP, returned as `quota.import_left`, the modal shows 4K 剩余 N 次 and 导入剩余 N 次), 下载 4K 原图 opens the site's own signed `?xianer_vip=ID&k=...` 4K download link in the default browser so the site counts the download against the same daily quota as the website — closed by ×, Esc or clicking the backdrop), **本地壁纸** (import-based wallpaper library: 「导入壁纸」 picks one or more images with a multi-select file dialog and copies them into `%LOCALAPPDATA%\XianerShell\wallpapers\local`; the 4-column cover grid lists every imported copy, clicking a card applies it through `IDesktopWallpaper`, hovering reveals a × that removes it from the library and deletes the copy — unless it is the current wallpaper, in which case the shell switches to another one first; the top rows also carry the five fit presets and a 壁纸轮播 toggle with 5 分钟 / 15 分钟 / 30 分钟 / 1 小时 intervals that rotates through the list on a host-window timer even while the panel is closed; wallpapers can also arrive from the online detail modal's 导入到本地) and **桌面美化** (account card, Dock / island / auto-start toggles, per-item appearance for Dock and island — opacity 不透明 / 半透明 / 完全透明 plus horizontal & vertical position offsets in 8 logical px steps with click-to-zero, and pinned-item management). Launching `Xianer.exe --panel` (the desktop shortcut) opens the panel straight away; launching the exe while an instance is already running posts “open the panel” to that instance instead of starting a second one. Wallpapers come from xianer.vip `/wp-json/xianer/v1/wallpapers` (per=12, `q=` UTF-8-escaped search and `featured=1` carousel list backed by `wall-api.php` + `inc/wall-carousel.php`, with fallback to the top 12 hot when the admin list is empty), thumbnails are served from a shared memory-LRU + disk cache and drawn from a GPU bitmap atlas, originals cache under `cache\wallpapers`, and the search box is a real child EDIT control (Enter submits, Esc closes; the query and placeholder are painted by the panel with the magnifier at the right) that never blocks the UI thread.

**Account**: device-code login — the app opens the system browser at `xianer.vip/device?code=…`, polls the token endpoint, stores the token in Windows Credential Manager (never in JSON) and shows the VIP status on the panel's account bar. Server side lives in `wp-content/themes/xianer/inc/device-auth.php`.

**Launchpad** (`XianerShell.Launchpad`, 1240×800 logical px, opens pulled up above the Dock like the Start menu — bottom edge 10 logical px over the Dock bar, horizontally centred on the Dock's monitor, clamped inside the work area; its scale is the monitor's DPI clamped so the grid fits the work area): borderless semi-transparent panel (no outline stroke; background at 80% alpha over a rounded D2D fill so the wallpaper/windows show through); 7×4 grid of **desktop shortcuts only** (icons have no backing tile — the cell only highlights on hover) (top-level `.lnk`/`.url` of the user and public Desktop folders, scanned flat every open with a 2 s cache, `XIANER_DESKTOP_DIR` overrides for tests; Start-menu entries are no longer listed) with live type-to-filter search, paging (←/→/PageUp/PageDown/wheel, wrap-around) and Enter/click launching. Clicking anywhere outside the launchpad closes it (it activates itself on open so losing activation via `WM_ACTIVATE(WA_INACTIVE)` hides it, with a 120 ms foreground poll as fallback that also catches a click outside when `SetForegroundWindow` was refused); Esc with an empty query or the × button closes it and hands focus back to the previous window. Rendering is split into a chrome surface (panel, title, search box, pager dots, footer) and two full-window transparent page surfaces; a page turn pre-renders the incoming page off-screen and then slides both surfaces with compositor transforms only (220 ms cubic ease-out, 15 ms ticks, nothing is rasterized during the slide; clicks are ignored until it lands). Icons are extracted on a persistent STA worker at the tile's exact physical pixel size (`round(64 × scale)`: 64 px at 100 %, 96 px at 150 %, clamped 32–256, recomputed when the monitor DPI changes), resolved through a process-wide asset cache (in-memory LRU shared with the Dock → disk cache → shell extraction), prefetched for every page when the launchpad opens, and persisted per app under `%LOCALAPPDATA%\XianerShell\cache\icons\<px>\<key>.bin` (one directory per pixel size, validated against the source file's size/mtime stamp so replaced shortcuts refresh automatically; cache v2 stores icons premultiplied, since `IShellItemImageFactory` returns straight alpha); stale files from removed apps are pruned on start. All icons on screen come from GPU bitmap atlases (one 1024² atlas per window, packed with shelf packing and transparent padding, page-LRU evicted when full); hiding the window releases the atlas textures. Cold start extracts 95 icons in ~2.2 s; a new process then hits the disk cache and has all of them in ~100 ms.

**Taskbar mirroring** (`services/taskbar_mirror`): a dedicated STA thread owns all UI Automation objects, reads the system taskbar's buttons (Win11 `Taskbar.TaskListButtonAutomationPeer`, Win10 `MSTaskListWClass` fallback) with `IUIAutomation2` connection/transaction timeouts and a per-scan budget, is triggered by `SetWinEventHook` (window create/destroy/rename, coalesced by a 180 ms debounce) plus an 8 s fallback, diffs every snapshot and only posts changes to the UI thread. The Dock shows those buttons after its pinned items (separated by a thin line, de-duplicated against pinned apps), and clicking one behaves like a taskbar click: the real top-level window is located (AppUserModelID → packaged-app family → explorer → cached UIA window handle → window title) and restored, brought to front or minimised if already in front — first closing an open Start menu or a shell flyout such as Quick Settings so the system foreground lock is released — while a button with no running window launches its `shell:AppsFolder\<AUMID>` entry. Right-clicking a tile opens a context menu (open / remove pinned; switch to / close the running window, located via UIA window handle → AppUserModelID property → packaged-app family path → activate-and-check fallback). **System tray mirroring**: the same STA thread also reads the notification area's buttons (`SystemTray.*` controls, clock and show-desktop excluded), takes the icon glyph from the button's raw-view text child, resolves pinned tray icons by window/process name; the tray is no longer laid out tile by tile — it collapses into one chevron button at the right of the Dock that opens the **control centre** (see below), and clicking/right-clicking a remaining tray row invokes the real button or opens the real tray button's context menu through UIA. Scans are skipped while the taskbar is in menu mode or an explorer XAML popup is visible (UIA returns 0 buttons then and would otherwise blank the Dock); `dock.tray` toggles the feature (tray menu “托盘区镜像”). The Dock registers as an AppBar (`SHAppBarMessage`) so maximized windows stop above it (162 px strip at 150% scaling), steps aside while a full-screen app is in front, and unregisters when hidden. When the system taskbar is unavailable it falls back to `EnumWindows` (`XIANER_MIRROR_MODE=windows` forces this); hiding the Dock stops the worker entirely. The tray menu also toggles Dock and island visibility, and auto-start (`HKCU\…\Run`, value `XianerShell`).

**Launchpad, hover previews and the control centre**: the Dock's tooltip-free tiles show Dock and taskbar apps; hovering a tile for 450 ms pops a **window preview** (`shell/dock_preview`, `XianerShell.Preview`): one card per top-level window (up to 4 columns) with a live DWM thumbnail (`DwmRegisterThumbnail`, minimised windows included) fitted to the window's real aspect ratio inside its slot (centred, dark letterbox bars; minimised windows derive their size from `GetWindowPlacement`'s normal rect because `GetWindowRect` returns the -32000 iconic placeholder) and a single bottom caption line with the window's small icon plus its ellipsized title (no separate panel header and no outer frame around the popup; cards draw no hover box either); clicking or right-clicking the popup closes it, and it also closes on mouse leave, Esc or focus loss; apps with no window show nothing. Hovering a card switches to an **in-place peek** (`XianerShell.Peek`): a topmost overlay window placed exactly over that window's on-screen rectangle at its original size (minimised windows use the normal rect from `GetWindowPlacement`; the rect is clipped to the monitor and only falls back to an aspect-fit scale when the window lies on another display) draws a live DWM thumbnail that fills the overlay — no background and no black mask around it — layered just under the preview popup so the cards stay usable; the overlay is `WS_EX_NOACTIVATE`, hit-tests as `HTTRANSPARENT` (clicks pass through, a click on it closes the preview), and while it is up the Dock ignores the explorer `ABN_FULLSCREENAPP` broadcast caused by our own overlay so the Dock does not hide itself; hover detection uses the cursor position poll so hover survives the overlay's z-order changes. The right-hand chevron opens the **control centre** (`shell/tray_panel`, `XianerShell.TrayPanel`, 320 logical px wide, GDI double-buffered + DWM rounded corners, `WS_EX_LAYERED` at 86% alpha and no outline so the panel is borderless and semi-transparent): two toggle tiles for **Wi-Fi** (WLAN API `WlanSetInterface` radio state, showing the current SSID; “不可用” when the machine has no WLAN interface) and **Bluetooth** (WinRT `Radio::SetStateAsync`, “已开启/已关闭”), a **volume** slider with a mute button (Core Audio `IAudioEndpointVolume`, draggable track) and a **brightness** slider (DDC/CI `SetVCPFeature` on the physical monitor), then a single **icon-only grid** (6 columns, no text labels) split into two groups: the remaining real tray buttons (emoji panel, input indicator, apps) get their own row at the top, a 1 px divider separates it from the **hidden tray icons** (captured from the system overflow flyout, colour-keyed to transparent alpha) laid out in the grid below (hover highlights, right-click opens the real tray context menu); the section title was dropped too. Clicking a hidden icon hides the panel and triggers the matching button inside the overflow flyout through UIA (matched by name, fallback by index); clicking a Wi-Fi/Bluetooth/mute tile or dragging a slider runs on a dedicated worker thread (`services/quick_controls`) so the UI thread never blocks. The hidden-icon cache is captured once at start-up only (failed captures are retried at most once a minute): capturing needs to open the real system overflow flyout briefly, and refreshing it after the panel closed made that flyout flash in the bottom-right corner every time the chevron was clicked, so there is no refresh on panel close; the foreground window is handed back afterwards. The panel activates itself on open, so clicking anywhere outside, switching focus or pressing Esc closes it reliably and returns focus to the previous window; the Dock skips hover previews while the panel is open.

**Dynamic island** (`XianerShell.Island`, top-centre of its selected monitor — primary by default): one borderless topmost window with three shapes — sliver 168×36 (clock + playing dot), capsule 360×56 (hover: clock, date, media title/artist), expanded 440×172 (click: clock/date, CPU/RAM, ↓↑ network rate and disk read/write rate, media title + previous / play-pause / next buttons, and a 20-band spectrum strip along the bottom). Hover expands sliver→capsule, leaving collapses after 700 ms; expanded collapses 5 s after the pointer leaves, or on a click outside the media buttons. A rounded-capsule hit test makes the corners click-through. Media state comes from SMTC (`GlobalSystemMediaTransportControlsSessionManager`, MTA worker polling once per second, posting only on change; the three buttons call `TrySkipPreviousAsync` / `TryTogglePlayPauseAsync` / `TrySkipNextAsync`). The spectrum is a WASAPI loopback capture on the default render endpoint (event-driven, 1024-point FFT, 20 log-spaced bands 50 Hz–12 kHz, 33 ms publish throttle, silent decay then idle with no notifications). CPU/RAM/network come from `GetSystemTimes`, `GlobalMemoryStatusEx` and `GetIfTable2`; disk read/write rates come from PDH (`\PhysicalDisk(_Total)\Disk Read/Write Bytes/sec`, disabled cleanly if the counters are unavailable). Hiding the island stops both workers, drops the renderer and trims the working set; `island.visible` persists.

**Multi-monitor and per-monitor DPI** (`src/platform/monitor`): monitors are enumerated with physical bounds, work area, effective DPI (`GetDpiForMonitor`) and device name. The tray menu has "Dock 所在显示器" and "灵动岛所在显示器" submenus with a check on the effective monitor; choosing the primary stores an empty value ("follow the current primary"), so `dock.monitor` / `island.monitor` in settings may be empty or a device name such as `\\.\DISPLAY2`. A device that is not present falls back to the primary monitor and logs it. Moving the Dock migrates its AppBar reservation (unregister, re-register, `ABM_SETPOS` on the new monitor), its layout and its icon extraction (icons are re-extracted at the new pixel size); the island recentres on the top edge of its monitor. The settings panel picks the monitor under the pointer at open time and centres in that monitor's work area; the launchpad opens pulled up above the Dock on the Dock's monitor; their scale is the monitor DPI clamped by `UiFitScale` so a high-DPI small screen still shows the whole window (e.g. the launchpad at 300% on a 1920×1080-class work area scales to 2.41 instead of 3.0). Every window handles `WM_DPICHANGED` (new DPI from `wParam`, suggested rectangle from `lParam`) and `WM_DISPLAYCHANGE` (re-resolve monitor, fall back to primary if it disappeared, clamp/recentre, recreate surfaces, re-render). The panel keeps its dragged position clamped into the target work area; the launchpad re-anchors above the Dock.

**Release**: `.github/workflows/release.yml` runs on every `v*` tag: it verifies the tag matches `project(XianerShell VERSION …)`, configures, builds and tests with the same steps as CI, packages the zip and attaches the zip plus a SHA-256 checksum to a generated GitHub Release. `scripts/benchmark.ps1` reproduces the reference-hardware numbers in `docs/PERFORMANCE.md`.

**Dock replaces the taskbar** (`services/taskbar_hide`, `dock.hide_taskbar`, off by default): the Dock gains a **launchpad button** (leftmost tile, vector 3×3 blue rounded squares — click opens/closes the Xianer launchpad) and a **Start button** right next to it (vector Windows logo, four blue squares — click opens/closes the real Windows Start menu by sending the Win key — the taskbar Start button's UI Automation `TogglePattern` returns success but is silently blocked by the foreground lock when another app window is foreground (the first click did nothing and only a second click popped the menu), so UI Automation is only used to close a menu whose Start button already reports `ToggleState_On`); after opening, the SearchHost Start window is moved up so its card sits just above the Dock bar instead of overlapping the Dock icons (an idempotent `SetWindowPos` targeting `Dock bar top − gap` above the Dock's bar rect, keeping the window's taskbar-height bottom padding); both vector glyphs span the same `kIconFill` box as every app icon on the Dock. The former show-desktop strip at the right edge was removed (it rendered as a stray short vertical line under the tray chevron); Show Desktop is still available through the Shell verb / Win+D. With 「隐藏系统任务栏（Dock 代替）」 (tray menu or the panel's taskbar toggle) the real taskbar windows (`Shell_TrayWnd`/`Shell_SecondaryTrayWnd`) are hidden by making them layered-transparent (`WS_EX_LAYERED | WS_EX_TRANSPARENT`, alpha 0, mouse clicks pass through) — visually gone so the Dock stands in for the taskbar, yet the windows stay visible to the shell so their XAML/UI Automation tree remains readable: taskbar-button mirroring, the tray mirror and the Start button all keep working while the taskbar is hidden. Turning the setting off, hiding the Dock or leaving the shell restores the original extended style and opacity (startup also recovers a taskbar left layered-hidden by a crashed run). Explorer restarts and display changes re-apply the state. While the taskbar is hidden the Dock stops giving way to its invisible strip: the shell's appbar manager still clamps `ABM_SETPOS`/`ABM_QUERYPOS` against `Shell_TrayWnd`, so `DockWindow::SetTaskbarHidden` keeps the reserved work area as returned but positions the Dock window itself against the monitor bottom, and the bar drops down to the screen edge as soon as the taskbar is hidden (and moves back up when it returns). In addition, clicking a pinned item on the left of the Dock follows taskbar semantics: if an app is already running its window is restored/switched/minimised instead of launching a second instance, otherwise the normal launch runs. The Dock's context menu still carries 「退出 Xianer Shell」 as a safety exit.

**Floating Dock** (`dock.floating`, off by default, toggled by 「浮动显示」 at the top of the settings panel's Dock page): the Dock does not register an AppBar (it unregisters an existing one), so it reserves no work area and other apps' maximised windows extend to the screen bottom behind/under it; the bar centres on the Dock monitor's physical bounds and pins to the monitor bottom. When the taskbar is hidden and the Dock floats, `TaskbarHide::SetFullWorkArea` also extends the primary monitor's work area to the monitor bottom via `SystemParametersInfo(SPI_SETWORKAREA … SPIF_UPDATEINIFILE)` (remembering the previous bottom and restoring it when the option is turned off or the shell exits), because a layered-transparent taskbar still reserves its strip. Dock background and icon tiles are ordered so the glass background always stays below every icon tile after layout/DDPI changes.

Measured: `Xianer.exe` ≈ 1,156 KB (1,184,256 bytes), zip ≈ 563 KB (576,526 bytes). Working set ≈ 80 MB with the dock (3 pinned + 5 running apps + tray chevron), shared GPU core, settings, cached hidden-tray icons and the island visible; tray button mirroring adds ≈ 1 MB; the control-centre worker thread (Core Audio / WLAN / WinRT Radio / DDC-CI) adds ≈ 2 MB; the launchpad adds ≈ 13 MB while open (all 95 icons prefetched + 3 surfaces, ≈ 10 MB private) and hands it back on close (working set ≈ 3–6 MB trimmed); the panel adds ≈ 17 MB while open (featured carousel page + hero originals in GPU atlases, ≈ 57 MB private with decoded bitmaps in flight) and trims the working set to ≈ 2 MB on close; the island hidden trims to ≈ 2–5 MB. Idle CPU ≈ 0.3% of one core with the dock mirroring and the island sliver (one 8 s fallback scan of ~30–50 ms; the island itself adds no measurable timer work), ≈ 0.5% while the expanded island is showing live stats (one redraw per second), ≈ 0.1% with the island hidden, and one process-CPU tick (≈ 0.15%) over 10 s with the launchpad open (static, no timer); ~1% of one core only while the hover animation is moving or the launchpad page slides.

## Performance targets

| Metric | Target |
|---|---|
| Install package / single exe | ≤ 5 MB, zero runtime dependencies |
| Resident memory (working set) | ≤ 60 MB baseline (tray + dock + taskbar mirror), ≤ 80 MB with the dynamic island / widgets on a 4K display |
| Idle CPU | ≤ 0.3% of one core; zero frames rendered when nothing moves |
| Animation | 60 fps, compositor-driven (DirectComposition), no per-frame rasterization |
| Cold start | ≤ 300 ms to tray-ready |
| Process count | 1 |

## Feature scope

In: wallpaper library (online + local, xianer.vip), account / VIP, Dock, launchpad, taskbar and system-tray mirroring, dynamic island, clock, system monitor (CPU / RAM / network / disk), audio spectrum, settings, tray.

Out: music player, bundled video player, embedded browser runtime, script runtimes.

## Architecture in one line

One native process; Direct3D 11 + Direct2D rendering into DirectComposition visuals; all animation runs on the compositor (property changes only); every blocking call — UI Automation, icon extraction, HTTP, audio capture — lives off the UI thread and is event-driven.

See [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and [docs/ROADMAP.md](docs/ROADMAP.md).

## Build

Requirements:

- Windows 10 1809+ / Windows 11, x64
- Visual Studio 2022 (Desktop development with C++) or Build Tools 2022
- CMake ≥ 3.25 (the one bundled with VS works; `build.ps1` finds it automatically)
- PowerShell 5.1+

One-time toolchain install (if you don't have MSVC yet; prompts for UAC, downloads ~3–5 GB):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\install-toolchain.ps1
```

Build (Release):

```powershell
# configure + build (Release)
powershell -ExecutionPolicy Bypass -File scripts\build.ps1

# package dist\XianerShell-<version>-win64.zip
powershell -ExecutionPolicy Bypass -File scripts\package.ps1
```

Or directly:

```powershell
cmake --preset vs2022-x64
cmake --build --preset release
```

The built binary is `build\vs2022-x64\Release\Xianer.exe`. Logs go to `%LOCALAPPDATA%\XianerShell\shell.log`, settings to `%LOCALAPPDATA%\XianerShell\settings.json`.

Tests (built alongside the app, no framework needed):

```powershell
build\vs2022-x64\Release\XianerSettingsTests.exe
```

Benchmark (idle CPU, working set, threads/handles, package sizes on the current machine):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\benchmark.ps1
```

CI: GitHub Actions configures, builds, runs the tests with CTest and uploads the zip on every push. Pushing a `v*` tag whose version matches `CMakeLists.txt` (e.g. `v0.1.0`) runs `.github/workflows/release.yml`, which packages the zip and publishes a GitHub Release with the zip and its SHA-256.

## Repository layout

```
src/app        application lifecycle, single instance, message loop, tray menu, command routing
src/platform   Win32 primitives: logging, tray, file dialog, image decoding, shell icons, monitor
               enumeration / per-monitor DPI / work-area placement helpers (no UI logic)
src/core       D3D11/D2D/DirectComposition renderer, DirectWrite text cache, JSON DOM,
               bitmap atlases (packer + GPU pages), UTF-8 helpers
src/shell      Dock, dynamic island, settings panel, wallpaper browser, launchpad
src/services   settings store, wallpaper worker, HTTP, online wallpaper API, account (device-code),
               taskbar + system tray mirror, taskbar hide (dock replaces taskbar), start-menu index,
               shared asset cache (icons/thumbs memory LRU + disk), auto-start,
               media session (SMTC), audio spectrum (WASAPI loopback), system monitor
               (CPU / RAM / network / disk via PDH)
res            manifest, icon, resource script
scripts        build / package / benchmark
docs           architecture, performance budget, roadmap
```

## Rules of the codebase

1. The UI thread never blocks: no synchronous UI Automation, no network, no file I/O beyond tiny settings writes.
2. Rendering is GPU-only (D3D11/D2D → DirectComposition). No GDI+/GDI per-frame drawing, no screenshot-based blur.
3. Static means static: no timer-driven redraw loops; animations run only while active, driven by the compositor or a frame callback that stops.
4. No third-party runtime ships with the app. Dependencies must be static libraries or small, permissively licensed code.
5. Do not copy code from GPL projects (e.g. TranslucentTB) or reverse-engineer closed-source shells.

## License

MIT — see [LICENSE](LICENSE).
