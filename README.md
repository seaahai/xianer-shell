# Xianer Shell

A lightweight, GPU-composited Windows desktop shell — Dock, Dynamic Island, widgets, audio spectrum and a wallpaper client. Built with C++20 and Win32, **no WebView2, no Node, no Electron, no bundled media player**.

> 一个轻量、纯 GPU 合成的 Windows 桌面外壳：Dock、灵动岛、桌面组件、音频频谱与壁纸库。C++20 + Win32，单进程、单文件、零外部运行时。目标是在更少功能的前提下，比同类产品更流畅、更省内存。

## Status

**M0, M1 and most of M2 done.** The repository builds a single-process Win32 host with a single-instance guard, a tray icon and a GPU-composited dock: a `WS_EX_NOREDIRECTIONBITMAP` window holding one DirectComposition visual per element (glass bar, one surface per icon tile, a separator line between sections), each an `IDXGISwapChain1` drawn with Direct2D. App icons are extracted off the UI thread through `IShellItemImageFactory` on a persistent STA worker with a token-based job queue and rasterized once; hovering magnifies icons in a wave by changing only compositor transforms (no re-rasterization), and the animation timer stops as soon as the motion settles.

A JSON settings store (`%LOCALAPPDATA%\XianerShell\settings.json`; atomic replace, corrupt-file backup, 300 ms debounced save) persists Dock visibility, pinned items, the wallpaper and cached account info; the Dock falls back to built-in defaults when `dock.items` is empty. A DirectWrite text layer and a settings panel (`XianerShell.Panel`, 780×700 logical px, created on demand, released on close) drive the Dock toggle, pinned-item management through the system file dialog, local wallpaper fit presets and the online wallpaper browser (xianer.vip `/wp-json/xianer/v1/wallpapers`, disk + 36-bitmap LRU thumbnails, originals cached under `cache\wallpapers`, applied via `IDesktopWallpaper` on a worker thread).

**Account**: device-code login — the app opens the system browser at `xianer.vip/device?code=…`, polls the token endpoint, stores the token in Windows Credential Manager (never in JSON) and shows the VIP status on the panel's account bar. Server side lives in `wp-content/themes/xianer/inc/device-auth.php`.

**Launchpad** (`XianerShell.Launchpad`, 1240×800 logical px): 7×4 grid of Start-menu apps with live type-to-filter search, paging (←/→/PageUp/PageDown/wheel), Enter launches the first match, click launches and hides; icons are extracted on a persistent STA worker into a pixel cache and the app list is re-scanned lazily.

**Taskbar mirroring** (`services/taskbar_mirror`): a dedicated STA thread owns all UI Automation objects, reads the system taskbar's buttons (Win11 `Taskbar.TaskListButtonAutomationPeer`, Win10 `MSTaskListWClass` fallback) with `IUIAutomation2` connection/transaction timeouts and a per-scan budget, is triggered by `SetWinEventHook` (window create/destroy/rename, coalesced by a 180 ms debounce) plus an 8 s fallback, diffs every snapshot and only posts changes to the UI thread. The Dock shows those buttons after its pinned items (separated by a thin line, de-duplicated against pinned apps), and clicking one invokes the real taskbar button through `LegacyIAccessible::DoDefaultAction`. When the system taskbar is unavailable it falls back to `EnumWindows` (`XIANER_MIRROR_MODE=windows` forces this); hiding the Dock stops the worker entirely.

Next: dynamic island (sliver / capsule / expanded with SMTC media), clock/system-monitor/audio-spectrum widgets, multi-monitor polish.

Measured: `XianerShell.exe` ≈ 662 KB, working set ≈ 66 MB with the dock, its pinned icons and the mirrored taskbar buttons (≈ 61 MB private, 31 threads; ≈ 75 MB with the launchpad open, working set handed back on close), idle CPU ≈ 0.3% of one core with taskbar mirroring active (one 8 s fallback scan of ~30–50 ms) and 0% with the dock hidden, ~1% of one core only while the hover animation is moving.

## Performance targets

| Metric | Target |
|---|---|
| Install package / single exe | ≤ 5 MB, zero runtime dependencies |
| Resident memory (working set) | ≤ 60 MB with account + launchpad + taskbar mirror; ~40 MB baseline |
| Idle CPU | ≤ 0.3% of one core; zero frames rendered when nothing moves |
| Animation | 60 fps, compositor-driven (DirectComposition), no per-frame rasterization |
| Cold start | ≤ 300 ms to tray-ready |
| Process count | 1 |

## Feature scope

In: wallpaper library (online + local, xianer.vip), account / VIP, Dock, launchpad, taskbar mirroring, dynamic island, clock, system monitor, audio spectrum, settings, tray.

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

The built binary is `build\vs2022-x64\Release\XianerShell.exe`. Logs go to `%LOCALAPPDATA%\XianerShell\shell.log`, settings to `%LOCALAPPDATA%\XianerShell\settings.json`.

Tests (built alongside the app, no framework needed):

```powershell
build\vs2022-x64\Release\XianerSettingsTests.exe
```

CI: GitHub Actions configures, builds, runs the tests with CTest and uploads the zip on every push.

## Repository layout

```
src/app        application lifecycle, single instance, message loop
src/platform   Win32 primitives: logging, tray, file dialog, image decoding, shell icons (no UI logic)
src/core       D3D11/D2D/DirectComposition renderer, DirectWrite text cache, JSON DOM
src/shell      Dock (pinned + mirrored running apps), settings panel, wallpaper browser, launchpad
src/widgets    (M4+) clock, system monitor, spectrum
src/audio      (M4+) WASAPI loopback, event-driven
src/services   settings store, wallpaper worker, HTTP, online wallpaper API client, account (device-code), taskbar mirror, start-menu index
res            manifest, icon, resource script
scripts        build / package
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
