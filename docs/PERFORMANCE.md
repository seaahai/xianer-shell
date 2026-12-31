# Performance budget

These numbers are part of the product definition, not an afterthought. A change that regresses them must be justified in the PR.

## Targets

| Area | Budget | How it is measured |
|---|---|---|
| Distribution | single exe ≤ 5 MB, zip ≤ 3 MB | file size after Release build |
| Working set, baseline (tray only) | ≤ 30 MB | Task Manager / `Get-Process` working set |
| Working set, full (Dock + island + 2 widgets + account, no launchpad) | ≤ 60 MB | same, 10 min after start |
| Idle CPU | ≤ 0.3% of one core | `Get-Process` CPU delta over 60 s |
| Idle frames rendered | 0 | ETW / PresentMon frame count |
| Animation | 60 fps, p99 frame time ≤ 16.7 ms | PresentMon on the compositor |
| Cold start to tray-ready | ≤ 300 ms | event timestamp in `shell.log` |
| Launchpad open | ≤ 120 ms | UI timestamp delta |
| Process count | 1 | Task Manager |

## Design consequences

- No timer that fires faster than the work it enables. Polling intervals ≥ 1 s unless tied to a visible animation.
- Every redraw must have a reason: input, data change, or active animation.
- Memory-heavy objects (icon atlases, thumbnails, panel visual trees) are bounded, LRU-evicted and released when their UI is closed.
- No per-frame allocations in the render loop; brushes, layouts and brushes live in caches.
- Prefer `DirectComposition` property animation over re-rendering content.
- Measure before optimizing: any perf PR includes before/after numbers from the same machine.

## M0 baseline

Measured on the first green CI build (run [52970687641](https://github.com/seaahai/xianer-shell/actions/runs/52970687641), commit `ae9f27b`, windows-latest, MSVC 14.52, Release, static CRT):

| Metric | Value |
|---|---|
| `XianerShell.exe` | 164,864 bytes (161 KB) |
| Release zip (`XianerShell-0.1.0-win64.zip`) | ~87.6 KB |
| CI job time (configure + build + package) | ~38 s |
| Runtime dependencies | none (user32, shell32 only) |

The exe includes its manifest (PerMonitorV2 DPI, Common Controls v6) and is a single Win32 GUI binary; there is no runtime to install. Working-set numbers for the tray host will be recorded once measured on real hardware.

## M1 first slice — GPU renderer + dock placeholder

Measured on Windows with the CI artifact (`ae381f9`, run 52971960645), 3840×2160 @ 150% scaling, dock 520×88 logical px:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 175,616 bytes (171.5 KB) | ≤ 5 MB |
| Working set (tray + GPU dock) | 47.3 MB | ≤ 60 MB full, ~40 MB baseline |
| Private bytes | 55 MB | — |
| Threads / handles | 21 / ~370 | — |
| Idle CPU over 10 s | 0.00 s (0%) | ≤ 0.3% |
| Frames rendered while idle | 0 (paint-driven only, no timer) | 0 |

The dock is a `WS_EX_NOREDIRECTIONBITMAP` top-level window whose content is an `IDXGISwapChain1` (`FLIP_SEQUENTIAL`, `PREMULTIPLIED`) attached to a DirectComposition visual; Direct2D draws into the swap-chain back buffer and `Present(1, 0)` submits one frame per invalidation. No GDI/GDI+ drawing, no screen-grab blur, no polling timer.

Local build on the development machine (same display setup, MSVC 19.44.35230 / Windows SDK 10.0.26100, VS 17.14 generator) for comparison:

| Metric | Value |
|---|---|
| `XianerShell.exe` | 174,592 bytes (170.5 KB) |
| Working set | 42.4 MB |
| Private bytes | 53.9 MB |
| Threads | 20 |
| Idle CPU over 10 s | 0.00 s (0%) |
| Package zip | 92,753 bytes (90.6 KB) |
| Local clean configure + build | ~8 s configure, build incremental afterwards |

## M1 second slice — app icons + compositor hover magnification

Measured on the development machine (3840×2160 @ 150% scaling, 5 icons), `102fd9c` + local build of the icon/hover change:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 192,512 bytes (188 KB) | ≤ 5 MB |
| Package zip | 101,891 bytes (99.5 KB) | ≤ 3 MB |
| Working set (dock + 5 icon surfaces) | 52.5 MB | ≤ 60 MB full, ~40 MB baseline |
| Private bytes | 59.1 MB | — |
| Idle CPU, cursor away, 10 s | 0.16% of one core | ≤ 0.3% |
| CPU with hover magnification settled, 6 s | 0.000 s (0%) — timer stopped | 0 |
| CPU while sweeping cursor across icons, 6 s | 1.02% of one core — transform commits only | — |
| Icon extraction (5 apps, 79×79 px) | ~0.4 s total, off the UI thread | — |

How it works: the dock is one `Surface` for the glass bar plus one `Surface` per icon tile (each a 109×109 px composition swapchain, rendered once at 1.3× the resting size). Hovering updates only `IDCompositionVisual::SetTransform` per icon (scale anchored at bottom-center, wave 1.30 / 1.12 / 1.04) and a single `Commit` per 16 ms tick; nothing is rasterized during the animation, and the timer is killed when all scales reach their targets.

## M1 third slice — settings store (JSON, atomic write, debounced)

Measured on the development machine (3840×2160 @ 150% scaling, 5 default dock items), local Release build:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 399,872 bytes (390.5 KB) | ≤ 5 MB |
| Package zip | 191,047 bytes (186.6 KB) | ≤ 3 MB |
| Working set (dock + 5 icon surfaces + settings) | 52.6 MB | ≤ 60 MB full, ~40 MB baseline |
| Private bytes | 60.2 MB | — |
| Threads / handles | 24 / 462 | — |
| Idle CPU over 10 s | 0.000 s (0%) | ≤ 0.3% |
| Settings file | ~150 bytes, one read at start, one atomic write per change (300 ms debounce + flush on exit) | — |

The exe grew from 188 KB to 390 KB. The new code is only ~15 KB of it: the rest is the static CRT's locale-independent decimal conversion (`std::from_chars` / `std::to_chars` for `double`), which is table-heavy and lands in `.text`/`.rdata`. That is a deliberate trade for correct number handling in a single self-contained binary with no third-party JSON library; the binary is still under 8% of the 5 MB budget. If the budget ever gets tight, settings-only integers plus a hand-rolled decimal path would recover most of it.

Settings I/O stays off every hot path: one ~150-byte read at startup, and writes are coalesced by a single one-shot timer (300 ms) and flushed synchronously on exit. Startup, idle CPU and memory numbers are unchanged within measurement noise (working set +0.1 MB for the parsed settings and JSON code pages touched once).

## M1 fourth slice — panel, DirectWrite, online wallpaper library

Measured on the development machine (3840×2160 @ 150% scaling, 5 default dock items, panel 780×700 logical = 1170×1050 px), local Release build, end-to-end test driving the real window with a local mock of the wallpaper API:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 506,880 bytes (495 KB) | ≤ 5 MB |
| Package zip | 240,700 bytes (235 KB) | ≤ 3 MB |
| Working set, dock + settings (baseline) | 55.3 MB | ≤ 60 MB full, ~40 MB baseline |
| Working set, + settings panel open | 61.3 MB (+6.0) | — |
| Working set, + wallpaper browser with 12 thumbnails | 67.9 MB (+12.6) | — |
| Working set after the panel closes | 2.9 MB (trimmed, see below) | — |
| Private bytes, baseline → after first library visit | 59.8 → 71.0 MB (bounded) | — |
| Threads, baseline / panel open / library open | 25 / 25 / 27 | — |
| Idle CPU over 10 s, baseline | 0.000 s (0%) | ≤ 0.3% |
| Idle CPU over 6 s, settings panel open (static) | 0.000 s (0%) | 0 |
| Cold start to dock visible | ~320 ms (polling from Python) | ≤ 300 ms |

Two findings drove the final shape of this slice:

1. **A second `ID3D11Device` is not cheap.** The first working panel created its own `Renderer` with a fresh D3D11 device + D2D device on every open. That showed up as +10.4 MB working set / +16.5 MB private while open, **+18 threads** (driver worker threads), and — because the driver and heap high-water marks are not returned when the device is destroyed — the memory stayed behind after the panel closed. Moving the device into a process-wide `GpuCore` shared by the dock and the panel (each window keeps only its own D2D context, composition target and root visual) cut the panel's marginal cost to +1.5 MB private and +0 threads; the panel can then be created on open and destroyed on close as designed. Repeated open/close cycles are flat (no growth over 5 cycles).
2. **Temporary UI should hand its pages back.** After browsing, the panel's GPU bitmaps and WIC/WinHTTP working set sit in the process. Hiding the panel calls `SetProcessWorkingSetSize(-1, -1)`, which trims the *working set* only: private bytes stay (59.8 → 62 after a settings visit, → 71 after a library visit, and do not grow with further visits), and the next open faults pages back in on demand. The dock, which draws from swap-chain textures already in GPU memory, is unaffected (verified by screenshot before/after a trim).

The exe grew from 390 KB to 495 KB: DirectWrite, WinHTTP, WIC (`windowscodecs`), the panel UI and the API client. No CRT growth; the JSON code is unchanged. Cold start is unchanged because none of this is touched until the panel is opened.

What the end-to-end test verifies on the real binary (mock HTTP server on `127.0.0.1`, `XIANER_LIBRARY_BASE` override): panel appears at 1170×1050 and renders both views; the first request is `page=1&per=12&sort=yesterday&orientation=landscape`; twelve thumbnails are fetched and written to the disk cache; clicking a card downloads the original to `cache\wallpapers\online_1001.jpg`, sets it as the desktop wallpaper and persists `source = "online"`; switching sort issues a new request and re-uses the in-memory LRU for shared ids (no duplicate thumbnail downloads); toggling the dock and removing a pinned item persist immediately and resize the dock (564 → 462 px for 4 items @150%); closing hides the panel; the process exits 0 with the settings file intact. The settings unit test (`XianerSettingsTests`, run by CTest in CI) stays green.

## M2 — account, launchpad and taskbar mirroring

Measured on the development machine (3840×2160 @ 150% scaling, Windows 11 build 26300, default 5 pinned Dock items, 4 system taskbar buttons of which Explorer is de-duplicated → 8 dock tiles), local Release build, real system taskbar:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 677,888 bytes (662 KB) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 319,587 bytes (312 KB) | ≤ 3 MB |
| Working set, dock + 5 pinned + 3 mirrored tiles | 65.6 MB | ≤ 60 MB full, ~40 MB baseline |
| Private bytes, same | 61.5–62.8 MB | — |
| Threads / handles | 31 / 675 | — |
| Working set, + launchpad open (95 apps, 95×72 px icons cached) | 74.7 MB (+9.2) | — |
| Private bytes, + launchpad open | 66.8 MB (+5.3) | — |
| Working set after hiding the launchpad | 5.9 MB (trimmed) | — |
| Private bytes after 3 more launchpad open/close cycles | 69.6 MB (bounded high-water) | — |
| Idle CPU over 10 s, dock visible + mirror worker running | 0.31% of one core (one 8 s fallback UIA scan of 30–50 ms; 0.16% on the dock-hidden control run is timer-granularity noise) | ≤ 0.3% |
| Idle CPU over 10 s, dock hidden (mirror worker stopped) | 0.00–0.16% (noise; no scans, no UIA thread) | ≤ 0.3% |
| UIA scan of the real taskbar (4–5 buttons) | 31–62 ms on the mirror thread, 0 ms on the UI thread | — |
| Taskbar change → dock updated (new window appears) | ~180–250 ms (180 ms debounce + scan + icon job) | — |
| `EnumWindows` fallback scan (5 windows) | 0–1 ms | — |

Notes:

- The taskbar mirror costs one STA thread, ~2 MB private and no measurable UI-thread time. Its idle CPU is one UIA `FindAll` every 8 s (the WinEvent hooks already deliver create/destroy/rename events within the 180 ms debounce; the fallback is only a safety net). The interval was raised from 5 s to 8 s after the 5 s build measured 0.47% idle CPU — the only knob that moved the number.
- Hiding the dock stops the mirror worker (joined, UIA released) — the control measurement shows no residual work while hidden; the launchpad's static idle CPU (0.26% over 6 s) is the same fallback scan landing inside that window.
- Launchpad memory is dominated by the 95 decoded icon bitmaps (72 px BGRA each plus D2D resources, ~2 MB pixels + surfaces): +9.2 MB working set while open, working set returned on hide, private bytes keep a ~2.8 MB high-water mark across cycles (bounded).
- Account (device-code login) adds no resident cost: the token lives in Credential Manager, settings cache a ~120-byte `account` block, and the only runtime state is a 1 Hz timer while a login is waiting (killed on success/cancel/expiry).
- The exe grew from 495 KB to 662 KB (account HTTP/settings cache, launchpad window + icon cache, start-menu index, taskbar mirror, UI Automation client).

What the end-to-end tests verify on the real binary (all run locally with `XianerShell.exe` built in Release):

- `mirror_e2e.py`: UIA snapshot published on startup (4→5 buttons when Paint launches, dropped back when it closes); dock grows/shrinks by exactly one 68-logical-px tile per mirrored button; mirrored Paint icon extracted (`画图`) and rendered; clicking the mirrored tile switches the foreground window to Paint through `Mirror: activate UIA … -> ok`; a running pinned app (Notepad) is de-duplicated (same tile count, no duplicate icon extraction); hiding the dock logs `Mirror: worker stopped` and no UIA scan happens while it is hidden; showing the dock restarts the worker and picks up the running app; `XIANER_MIRROR_MODE=windows` runs the whole flow through `EnumWindows` (5 windows in 0–1 ms, window-handle activation succeeds).
- Regression: `XianerSettingsTests` (including new `MirrorDisplayName` / AUMID / diff unit tests), `panel_e2e.py`, `settings_e2e.py`, `live_panel_e2e.py` (real xianer.vip API), `account_e2e.py` (mock device-auth server, Credential Manager round-trip) and `launchpad_e2e.py` all pass with the mirror running.
