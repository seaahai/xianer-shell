# Roadmap

## M0 — Skeleton (done)

- CMake + presets, CI on GitHub Actions, packaging script
- Single-instance host process, hidden message window, tray icon, log file
- Per-monitor-V2 DPI manifest, static CRT, no runtime dependencies yet

## M1 — Renderer + Dock icons + hover + wallpaper + settings

- [x] D3D11/D2D/DirectComposition core; one surface/visual per element, rasterized once
- [x] Compositor-only hover magnification (transform animation, timer stops when settled)
- [x] App icon extraction on a worker thread (`IShellItemImageFactory`) and click-to-launch
- [x] Settings store: JSON, atomic replace, corrupt-file backup, debounced save (dock visibility/pins + wallpaper fields)
- [x] Settings panel and DirectWrite text rendering (toggles, Dock item management, wallpaper picker)
- [ ] Generic icon/thumbnail atlas cache
- [x] Static wallpaper: local file to desktop via `IDesktopWallpaper`, tray picker and fit presets, applied on a worker thread
- [x] Online library backed by xianer.vip REST API, thumbnail cache (`/wp-json/xianer/v1/wallpapers`, disk + LRU thumbnails, original download)

## M2 — Account + Dock + taskbar mirroring

- Device-code login in the system browser, token in Credential Manager, VIP status
- Dock: pinned apps, running windows, hover magnification on compositor, AppBar support
- Taskbar mirroring on a dedicated STA thread with debounced WinEvent triggers and diff snapshots
- Tray area, clock, context menus

## M3 — Launchpad + dynamic island

- Native launchpad grid with disk-cached icons and compositor paging
- Dynamic island: sliver / capsule / expanded shapes, media info via SMTC

## M4 — Widgets + audio spectrum

- Clock, system monitor (CPU / RAM / disk / network), spectrum
- Event-driven WASAPI loopback and FFT; silent = no redraw

## M5 — Polish and v0.1 release

- Multi-monitor, per-monitor DPI edge cases, auto-start, installer-less zip
- Performance record on reference hardware, README benchmarks, release workflow
