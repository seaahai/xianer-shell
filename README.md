# Xianer Shell

A lightweight, GPU-composited Windows desktop shell — Dock, Dynamic Island, widgets, audio spectrum and a wallpaper client. Built with C++20 and Win32, **no WebView2, no Node, no Electron, no bundled media player**.

> 一个轻量、纯 GPU 合成的 Windows 桌面外壳：Dock、灵动岛、桌面组件、音频频谱与壁纸库。C++20 + Win32，单进程、单文件、零外部运行时。目标是在更少功能的前提下，比同类产品更流畅、更省内存。

## Status

**M0 done / M1 in progress.** The repository builds a single-process Win32 host with single-instance guard, tray icon, and a GPU-composited dock: a `WS_EX_NOREDIRECTIONBITMAP` window holding one DirectComposition visual per element (glass bar + one surface per app icon), each an `IDXGISwapChain1` drawn with Direct2D. App icons are extracted off the UI thread through `IShellItemImageFactory` and rasterized once; hovering magnifies icons in a wave by changing only compositor transforms (no re-rasterization), and the animation timer stops as soon as the motion settles. Clicking an icon launches the app. A JSON settings store (`%LOCALAPPDATA%\XianerShell\settings.json`; atomic replace, corrupt-file backup, 300 ms debounced save) persists Dock visibility and pinned items, and the Dock falls back to built-in defaults when `dock.items` is empty. Static wallpapers work from the tray: pick a local image, choose fill / fit / stretch / center / tile, and the file is applied through `IDesktopWallpaper` on a background worker (the previous wallpaper is restored untouched if a file is missing). Next: text rendering with a settings panel, then the online wallpaper library.

Measured: `XianerShell.exe` ≈ 392 KB, working set ≈ 52.6 MB with the dock, five icons and settings, 0% idle CPU, ~1% of one core only while the hover animation is moving.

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
src/platform   Win32 primitives: logging, tray, DPI, DWM, WinEvent (no UI logic)
src/core       (M1+) D3D11/D2D/DirectComposition renderer, animation scheduler
src/shell      (M2+) Dock, dynamic island, launchpad
src/widgets    (M4+) clock, system monitor, spectrum
src/audio      (M4+) WASAPI loopback, event-driven
src/services   (M1+) wallpaper API, account, settings store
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
