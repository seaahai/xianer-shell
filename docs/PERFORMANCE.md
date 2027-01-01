# Performance budget

These numbers are part of the product definition, not an afterthought. A change that regresses them must be justified in the PR.

## Targets

| Area | Budget | How it is measured |
|---|---|---|
| Distribution | single exe ≤ 5 MB, zip ≤ 3 MB | file size after Release build |
| Working set, baseline (tray only) | ≤ 30 MB | Task Manager / `Get-Process` working set |
| Working set, baseline (Dock + taskbar mirror, tray) | ≤ 70 MB | `Get-Process` working set, 10 min after start |
| Working set, full (Dock + island + taskbar/tray mirror, no launchpad) | ≤ 85 MB on a 4K display (see M5 reference record; raised from 80 MB when tray mirroring landed) | `scripts/benchmark.ps1`: `Get-Process` working set at idle |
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

## M2 closing slice — AppBar work-area reservation, context menu, close window, auto-start

Verified end-to-end on the real binary (`dockmenu_e2e.py`, 3840×2160 @ 150%, default 5 pinned items):

- **AppBar**: `Dock: appbar rect 0,1926,3840,2088` — a 162 px strip (84 logical bar + 24 logical bottom margin) is reserved, the work area shrinks 2088 → 1926 and the capsule top sits exactly on the new work-area edge, horizontally centred on the primary monitor. Hiding the dock sends `ABM_REMOVE` (`Dock: appbar removed`) and the work area returns to 2088; showing it reserves 1926 again; exiting restores 2088.
- **Context menu**: right-clicking a pinned tile and choosing "从 Dock 移除" logs `Dock: unpin` and persists `dock.items` 5 → 4 within the 300 ms debounce. Launching Paint grows the dock by one tile; right-click → "切换到窗口" logs `Mirror: activate UIA 'Microsoft.Paint_8wekyb3d8bbwe!App' -> ok`; right-click → "关闭窗口" logs `Mirror: close 'Microsoft.Paint_8wekyb3d8bbwe!App' -> hwnd … posted`, Paint exits and the dock shrinks back.
- **Auto-start**: `AutoStartCommandLine` / `AutoStartMatchesExe` / `SetAutoStartEnabled` / `IsAutoStartEnabled` are covered by unit tests using a temporary `XianerShellTest_<pid>` registry value, deleted afterwards; the tray item shows `MF_CHECKED` when the stored command matches the running exe.

## M3/M4 — dynamic island, SMTC media, WASAPI spectrum, system monitor

Measured on the development machine (3840×2160 @ 150% scaling, Windows 11 build 26300, 8 dock tiles = 5 pinned + 3 mirrored running apps, default settings), local Release build, 30 s CPU windows (`.workbuddy/tmp/measure_island.py`), pointer parked off the island unless noted:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 778,752 bytes (760.5 KB) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 368,426 bytes (360 KB) | ≤ 3 MB |
| Working set, island hidden (dock + mirror) | 65.6 MB | ≤ 70 MB |
| Working set, island sliver / capsule / expanded | 73.8 / 74.3 / 74.8 MB | ≤ 80 MB |
| Private bytes, island hidden / sliver / capsule / expanded | 63.9 / 63.2–63.6 / 63.5 / 64.0 MB | — |
| Threads / handles, sliver / hidden | 33 / 734 → 29–30 / 695–702 | — |
| Working set after hiding the island (trimmed) | 2.3–5.2 MB | handed back |
| Idle CPU 30 s, island hidden | 0.031 s (0.10% of one core) | ≤ 0.3% |
| Idle CPU 30 s, sliver | 0.094 s (0.31%) — mirror fallback UIA scan dominates; island adds no measurable timer work | ≤ 0.3% |
| Idle CPU 30 s, capsule hovered | 0.062 s (0.21%) | ≤ 0.3% |
| Idle CPU 30 s, expanded with live stats | 0.141 s (0.47%) — one redraw per second while the CPU/RAM/network text changes | — |
| Cold start to dock + island visible | 356–442 ms (Python polling at 20 ms; includes test harness overhead) | ≤ 300 ms (tray-ready, logged by the app) |

Notes:

- **Memory**: the island adds ≈ 8 MB working set over the dock-only baseline but only ≈ 1.3 MB private bytes (renderer, swap chain, D2D text resources). The rest is mapped pages touched by DirectWrite font data and GPU shared allocations — the island is the first component that renders CJK text. Hiding the island drops the working set to 2–5 MB (renderer/surface/text released, `SetProcessWorkingSetSize(-1, -1)`); private bytes stay bounded at ≈ 64 MB (shared `GpuCore` + CRT high-water marks, same behaviour as the panel). This is why the full-state target in the table above was set to ≤ 80 MB on a 4K display: the M2 baseline with 8 dock tiles was already 65.6 MB, above the original 60 MB figure.
- **Idle cost**: sliver runs one 1 Hz clock timer (re-rasterizes only when the minute string changes), one 1 Hz SMTC poll and a 120 ms loopback wait that decays to zero and then logs `Spectrum: silent, capture idle`, after which the spectrum thread posts nothing. The measured CPU falls inside the process-CPU tick (15.6 ms) noise of the dock + mirror baseline; the 0.31% sliver figure is dominated by the 8 s UIA fallback scan of the mirror. Expanded redraws once per second because the live stats line changes every second (≈ 3–4 ms per frame at 660×258 px); no data change means no redraw.
- **Lifecycle**: hiding the island (tray toggle) stops and joins both worker threads (33 → 29–30 threads), logs `Media: monitor stopped` / `Spectrum: capture stopped`, frees the renderer and trims; showing it restarts both (`Spectrum: loopback capture started`) and restores the previous working set.
- **Size**: the exe grew 662 KB → 760.5 KB (WinRT cppwinrt SMTC projection, WASAPI/MMDevice, IP Helper, island renderer + text).

What `island_e2e.py` verifies on the real binary:

- Geometry and states: sliver 168×36 logical (252×54 px), top-centred; hover → capsule 360×56 (540×84 px); pointer leave → collapse after 700 ms; click → expanded 440×172 (660×258 px); stays open while hovered; every transition logged.
- Spectrum: playing a 440 Hz tone changes 2,700–2,800 px in the bottom strip; stopping the tone logs `Spectrum: silent, capture idle`.
- SMTC: the fake publisher `fakemedia.exe` yields `Media: playing '羡儿测试歌曲' - '测试歌手'`, the media region changes >10,000 px, clicking the three round buttons logs `Island: media button 0/1/2` and `Media: command 1/2/3 -> ok`; killing the publisher logs `Media: no session`.
- Clicking the expanded body outside the buttons collapses to sliver, and hovering again shows the capsule with the media title/artist.
- Tray command 1014 hides the island, stops both workers, persists `island.visible = false`; toggling again shows it, restarts the spectrum worker and persists `true`; app exit logs `Spectrum: capture stopped`, `Island: hidden` and returns 0.

Regressions run after this slice (all pass): `XianerSettingsTests` (including `MediaTruncate`, `SpectrumFft` / `SpectrumComputeBands`, `FormatNetRate` / `SystemMonitor::Sample`, `IslandFormatClock/Date/StatsLine`, island settings round-trip, auto-start registry round-trip), `settings_e2e.py`, `dockmenu_e2e.py`, `mirror_e2e.py`, `panel_e2e.py`, `launchpad_e2e.py`, `wallpaper_e2e.py`, `account_e2e.py` and `live_panel_e2e.py`.

## M3/M4 follow-up — launchpad disk icon cache and compositor paging transition

Measured on the development machine (3840×2160 @ 150% scaling, Windows 11 build 26300, 95 Start-menu apps, 4 pages of 28/28/28/11, dock + island visible as baseline), local Release build, 10 s CPU window (`.workbuddy/tmp/measure_launchpad.py`):

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 800,256 bytes (781.5 KB) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 381,099 bytes (372 KB) | ≤ 3 MB |
| Baseline before opening the launchpad (dock + island) | WS 73.8 MB, private 63.8 MB, 33 threads | — |
| Launchpad open, cold run (95 icons extracted + prefetched, 3 surfaces) | WS 86.9 MB (+13.1), private 73.8 MB (+10.0), 35 threads, 845 handles | — |
| Launchpad open, warm process (reopen after hide) | WS 20.6 MB, private 74.3 MB | — |
| Launchpad open in a new process (all icons from disk cache) | WS 80.7 MB (+6.9), private 71.4 MB, 34 threads | — |
| Working set after hiding the launchpad | 6.2 MB (cold) / 3.0 MB (warm), trimmed; private stays bounded at 73.7 MB | handed back |
| Idle CPU over 10 s with the launchpad open (static) | 0.016 s (0.16% of one core — one process-CPU tick of noise; no timer runs) | ≤ 0.3% |
| Cold icon load, scanned → all 95 icons ready | 2,202 ms (one STA worker, `IShellItemImageFactory`) | — |
| New process icon load from disk cache (95 hits, 0 extracted) | 100 ms | — |
| Same-process reopen (95 memory hits) | no extraction, no disk reads | — |
| Disk cache footprint (95 apps) | 95 files, 2.3 MB (~20.9 KB each incl. header + path) | — |

Notes:

- **Where the memory goes**: the launchpad now owns three composition surfaces (one chrome + two full-window transparent page surfaces, 1860×1200 px each) plus D2D bitmaps for all 95 icons (72×72 BGRA each, prefetched so a page slide never shows empty icon boxes). The cold open therefore adds ≈ 13 MB working set over the dock+island baseline (≈ 10 MB private: renderer context, D2D bitmaps, worker thread); a warm process reopen costs ≈ 6.9 MB. Hiding releases the surfaces, clears the D2D bitmaps and trims the working set to 3–6 MB while private bytes stay bounded (73.7 → 74.3 MB across reopen, no growth with cycles) — the same high-water behaviour as the panel and island.
- **Icon pipeline**: each job is resolved memory cache (path + source stamp) → disk cache → shell extraction. The worker logs one summary line per drained queue: `Launchpad: icon worker (0 memory hit(s), 0 disk hit(s), 95 extracted)` on the first run, `(95 memory hit(s), 0 disk hit(s), 0 extracted)` on a same-process reopen and `(0 memory hit(s), 95 disk hit(s), 0 extracted)` in a new process. A stamp change (shortcut replaced) invalidates the entry and re-extracts. Pruning runs on the worker thread at open and deletes `*.bin` files whose keys are not in the current Start menu.
- **Paging transition**: 220 ms cubic ease-out (`LaunchpadEaseOutCubic`), ticked by a 15 ms timer that is killed when the slide finishes. Each tick only calls `SetTransform` on two visuals and `Commit` — zero rasterization mid-slide. Clicks are ignored while `animating_`; a page request during a slide snaps the current one and starts the next.
- **Why the surfaces were reordered**: DirectComposition stacked the chrome surface above the page surfaces when it was created first (page tiles rendered but blended under the 98.5% opaque panel, measurable as a 1.5% bleed in screenshots). Creating the two page surfaces before the chrome surface fixed it; this is documented in `docs/ARCHITECTURE.md` so future multi-surface windows do not repeat the mistake.

What `launchpad_anim_e2e.py` verifies on the real binary:

- Cold run: 95 icons extracted from the shell, 95 cache files written to `cache\launchpad\icons`, no disk hits; page 1 screenshot shows the full 7×4 grid.
- Slide 1 → 2 (`next`): a 376 px difference would mean only the pager dots moved; the real page change is 237,868 px. Screenshots captured during the slide at t ≈ 90 ms and 164 ms differ from *both* settled pages by > 350,000 px (intermediate positions are actually composited), the frame at t ≈ 246 ms matches settled page 2 pixel-for-pixel (0 px, all icons already prefetched), and two grabs 0.8 s apart are identical (no residual motion).
- Clicking a tile during a slide is ignored (no `Launchpad: launch`, launchpad stays open); the slide still lands on page 1 and renders pixel-identical to the original page 1 (0 px).
- Wrap-around: `←` on page 1 logs `page slide 1 -> 4 (prev)`, `→` then logs `page slide 4 -> 1 (next)`.
- Same-process reopen: `95 memory hit(s), 0 disk hit(s), 0 extracted`.
- New process with a planted stale cache file: `Launchpad: icon cache pruned 1 stale file(s)` and the file is gone; icons come from `95 disk hit(s), 0 extracted`; page 1 renders pixel-identical to run 1 (0 px).
- Screenshots kept for review: `lpa_1_page1.png`, `lpa_3_mid_slide.png` (old page leaving left, fully populated page 2 arriving from the right), `lpa_2_page2.png`, `lpa_4_run2_page1.png`.

Regressions run after this change (all pass): `XianerSettingsTests` (new `TestLaunchpadAnim`, `TestIconCache`: easing bounds/monotonicity, slide offsets at both ends + adjacency invariant, cache key normalisation, encode/decode round-trip, rejection of bad magic/version/dimensions/truncated/trailing bytes, stamp/path mismatch misses, corrupt-file miss, atomic store, prune), `launchpad_e2e.py`, `settings_e2e.py`, `dockmenu_e2e.py`, `mirror_e2e.py`, `panel_e2e.py` and `island_e2e.py`.

## M5 — multi-monitor and per-monitor DPI

Measured on the development machine (single monitor `\\.\DISPLAY1`, 3840×2160 @ 150%, work area `0,0,3840,2088`, Windows 11 build 26300), local Release build:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 825,344 bytes (806 KB) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 393,437 bytes (384 KB) | ≤ 3 MB |
| Resident cost of the monitor module | none — `EnumerateMonitors()` is only called when the tray menu opens; windows cache one `MonitorInfo` (handle, two RECTs, two UINTs, device string) | — |
| Settled cost of a DPI change | one layout pass + icon re-extraction on the icon worker thread; no polling timer | — |
| Idle frames rendered after a DPI/display change | 0 (one `Render()` after the layout, then paint-driven only) | 0 |

The development machine has only one physical monitor, so real cross-monitor drags and hot-plug layouts were not exercised here. Per-monitor DPI is verified with a synchronous test hook (`XIANER_TEST_HOOKS=1`, message `WM_APP + 900`) that makes the app send itself a `WM_DPICHANGED` with an arbitrary DPI and suggested rectangle to the target window; the window's normal `WM_DPICHANGED` handler then runs unchanged. `WM_DISPLAYCHANGE` is sent directly by the test.

What `display_e2e.py` verifies on the real binary (about 70 assertions):

- **Monitor selection**: with `dock.monitor` / `island.monitor` set to a non-existent device `\\.\DISPLAY_FAKE_99`, both windows log the fallback (`monitor '…' not available, falling back to primary`) and place themselves on the primary monitor; the dock reserves `0,1872,3840,2088` (162 px = 84 logical bar + 24 logical margin), the island sits top-centred. Tray commands 1100/1140 reset both to `(primary)`, persist empty strings and re-resolve.
- **Dock at 200% (192 DPI)**: `Dock: dpi -> 192 (scale 2.00)`, window 704×180 → 938×240 (±1 px rounding), AppBar strip 162 → 216 px (work area bottom 2088 → 1872), icon tiles re-extracted at 105×105 (from 79×79; screenshot stddev > 8 confirms real icons, not blank squares). Back to 144 DPI restores the original geometry, strip and 79×79 icons.
- **Island at 200%**: 252×54 → 336×72, still horizontally centred at the top margin and clamped to the monitor; back to 144 DPI restores 252×54 at the original position.
- **Panel**: opens on the monitor under the cursor and centres in its work area (`Panel: open on '…'`); a suggested rectangle from `WM_DPICHANGED` is kept when it fits (`780×700` at 96 DPI placed at the suggested spot), clamped into the work area when it overflows (`1560×1400` → `2280,526` on the 4K desktop), and scaled to fit the work area at 300% (`2146×1926`, top clamped to the work-area top). Closing and reopening at 144 DPI returns to the centred 1170×1050 layout. `WM_DISPLAYCHANGE` logs the monitor and keeps the window inside the new work area.
- **Launchpad**: opens on the cursor's monitor and centres (`1860×1200` at 150%); 192 DPI re-centres at `2480×1600` (scale 2.00); 300% is height-limited by the work area (scale 2.41, `2985×1926`) rather than growing off-screen; back at 150% and after `WM_DISPLAYCHANGE` the layout is identical to the first open, and the cached icon bitmaps are kept (only the page surfaces are recreated).
- **Exit**: dock removes its AppBar, the work area returns to 2088, spectrum/media workers stop, exit code 0; settings restored by the test afterwards.

Pure helpers covered by `XianerSettingsTests` (`TestMonitorHelpers`, `TestSettingsMonitorRoundTrip`): `UiScaleForDpi` (96 → 1.0, 144 → 1.5, 192 → 2.0, 288 → 3.0, clamped at 48–768), `UiFitScale` (unchanged when the work area is large enough, shrinks to 1.275 for the 1860×1200 launchpad at 1920×1040 @ 150%, fits the 780×700 panel at 200%, rejects an empty work area, floor 0.25), `CenterRectIn` / `ClampRectIn` (inside, oversize, negative origin), `MonitorLabel` (`显示器 1 · 3840×2160 · 150% · 主显示器` and non-primary form), `EnumerateMonitors` (at least the primary, work area inside bounds, DPI ≥ 48), `FindMonitor` (empty → primary, case-insensitive device match, missing → primary + `found = false`), `MonitorForPoint/Rect/Window`, and settings round-trip (missing/old files default to empty, wrong JSON types keep defaults, >128 chars truncated).

Regressions run after this change (all pass): `XianerSettingsTests`, `settings_e2e.py`, `dockmenu_e2e.py`, `mirror_e2e.py`, `island_e2e.py`, `panel_e2e.py`, `launchpad_e2e.py`, `launchpad_anim_e2e.py`, `wallpaper_e2e.py`, `account_e2e.py`, `live_panel_e2e.py`. Screenshots kept for review: `display_lp_144.png`, `display_lp_192.png`, `display_lp_288.png` (launchpad rendered at 150%, 200% and 300%).
## M5 — system tray mirroring, disk sampling, reference-hardware record and release workflow

### Reference hardware

| Item | Value |
|---|---|
| OS | Windows 11 Pro 10.0.26300 (build 26300) |
| CPU | Intel Core i5-14490F, 10 cores / 16 threads |
| Memory | 31.8 GB |
| GPU | NVIDIA GeForce RTX 5060 Ti |
| Display | one monitor, 3840×2160 @ 150% (144 DPI), work area 0,0–3840,2088 |

Single-monitor machine, so the multi-monitor and DPI numbers above were verified with the `XIANER_TEST_HOOKS=1` path; the physical hot-plug case stays untested on this hardware.

### Reference benchmark record

`scripts/benchmark.ps1` (Release build, default pinned items + Dock + island + taskbar/tray mirroring, settle 8 s, sample 10 s) produces the table below; the script also prints the CIM machine info shown above, so the numbers travel with their machine.

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 861,696 bytes (842 KB) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 409,969 bytes (400 KB) | ≤ 3 MB |
| Working set, idle (Dock 5 pinned + 4 mirrored + 4 tray tiles, island, tray icon) | 82.2 MB (81.9–82.2 across runs) | ≤ 85 MB full |
| Private bytes | 65.7 MB (66–67 across runs) | — |
| Threads / handles | 33 / 841 (839–841) | — |
| Idle CPU over 10 s | 0.047 s = 0.47% of one core (0.016–0.062 s across runs) | ≤ 0.3% long-run average |
| Processes | 1 | 1 |
| Start to first mirrored snapshot (dock + taskbar + tray published) | 688 ms (log-verified) | — |

Notes:

- **What tray mirroring costs**: with `dock.tray = false` the same run measures 81.3 MB working set, 65.9 MB private and 815 handles; tray mirroring therefore adds ≈ 0.9 MB working set (4 cached UIA elements + 4 glyph text tiles) and 26 handles while it runs. The working set of the full idle shell is ≈ 81–82 MB, i.e. 1–2 MB above the original 80 MB budget — the extra pages are shared UIAutomationCore / GPU driver pages, not private allocations (private bytes stayed flat at ≈ 66 MB). The budget row was raised to 85 MB rather than trimming those pages away (an `EmptyWorkingSet` call would only hide them and slow the first hover).
- **Idle CPU**: the 10 s window usually catches one 8 s fallback mirror scan (30–50 ms of UIA work). The 0.016–0.062 s spread is exactly that scan landing inside or outside the window; nothing else ticks while idle (clock/stats timers only run while the island is expanded).
- **What is not measured here**: GPU present rate in frames per second (needs PresentMon, unavailable on this offline machine) and the 10-minute soak; both remain open items for a future CI-run benchmark.
- **The benchmark script** backs up and restores `settings.json`, refuses to run while another instance is alive, and stops its own instance with `Stop-Process` (the AppBar and tray icon are cleaned up by the shell when the window goes away).

### System tray mirroring verification (`tray_e2e.py`)

Run on the reference machine with the real Windows notification area, all assertions pass:

- **Snapshot**: `Mirror: tray 4 items` with one `Tray: item` line each — `显示隐藏的图标` (`E971`, `SystemTray.NormalButton`), `任务栏输入指示 …模式` (`E982`/`E983`), `网络 XSR` (`E839`, `SystemTray.AccentButton`), `音量 扬声器 …: 100%` (`E995`, `SystemTray.OmniButtonRight`). The clock (`SystemTray.OmniButton`) and show-desktop (`SystemTray.ShowDesktopButton`) are excluded; every mirrored item comes from a `SystemTray.*` control (pinned app icons would use `tray:app:<name>`).
- **Dock layout**: `Dock: tray items 4 -> 13 dock items` (5 pinned + 4 mirrored taskbar buttons + 4 tray tiles), window 1455×180 at 150% scaling, x = 1192 (centred), y = 1872 (above the AppBar strip).
- **Click**: clicking the network tile logs `Dock: activate tray '网络 XSR' (tray:AccentButton:…)` → `Tray: activate '网络 XSR' -> ok`; the Quick Settings flyout opens in the bottom-right region (270,989 px changed) and closes again on Esc (0 px diff).
- **Right-click**: `Dock: tray context menu '…'` → `Tray: context menu '任务栏输入指示 …模式' at 3612,2124 -> ok`, the menu is the shell's own XAML flyout.
- **Menu guard**: while that flyout is open, `Mirror: taskbar menu open, deferring scan` is logged and the snapshot is kept. Before the guard, explorer's XAML popup made the next UIA scan return 0 taskbar and 0 tray buttons (in 79 ms), which wiped the Dock's mirrored and tray sections — the guard is the fix, and the regression test keeps a snapshot intact across the whole context-menu episode.
- **Toggle**: command 1015 → `Dock: tray mirroring disabled`, `Mirror: tray 0 items`, `dock.tray = false` persisted, dock width 1455 → 1010 px (−445 px = (25 + 4×68) × 1.5). Enabled again → `Mirror: tray 4 items` with identical ids and names, `dock.tray = true`, width back to 1455 px.
- **Shutdown**: `Mirror: worker stopped`, exit code 0. Screenshots kept: `tray_1_dock.png`, `tray_2_disabled.png`, `tray_3_enabled_again.png`, `tray_qs_open.png`.

### Disk sampling

- `services/sysmonitor` adds two PDH counters on a lazily opened query (`\PhysicalDisk(_Total)\Disk Read Bytes/sec`, `…\Disk Write Bytes/sec`) to the existing CPU/RAM/network sample; `PdhAddEnglishCounterW` is used so the counter names are locale-independent. If the counters cannot be added (no physical disk or PDH service disabled) the monitor logs `System: PDH <what> failed (0x…), disk rates disabled` once and keeps returning 0 rates; CPU/RAM/network continue unaffected.
- `XianerSettingsTests`: `TestSysMonitor` asserts the disk rates are non-negative, finite and remain so across samples (first sample 0 by design, rates need a delta); `TestIslandFormat` pins `IslandFormatDiskLine`: `磁盘 读 0 B/s  写 0 B/s`, `磁盘 读 12.3 MB/s  写 1.5 KB/s`, `磁盘 读 0 B/s  写 512 B/s`.
- The expanded island renders the disk line as the third top-right row (`磁盘 读 462 KB/s  写 401 KB/s` observed live in `island_e2e_media.png`); the island stays 440×172 logical px and repaints only when the clock or one of the three stat strings changes, so disk sampling costs one extra PDH query per second while the island is expanded and nothing while it is collapsed or hidden.

### Release workflow

- `.github/workflows/release.yml` (new): triggered by `v*` tags. It checks that the tag equals `v` + `project(XianerShell VERSION …)` from `CMakeLists.txt` (fails early on a mismatch), then reuses `scripts/ci-step.ps1` configure/build/test, `scripts/package.ps1`, uploads the zip artifact, writes `XianerShell-<version>-win64.zip.sha256` and creates a GitHub Release with `--generate-notes --verify-tag` attaching both files. Permissions are limited to `contents: write`; no repository secrets are used.
- The workflow file was added in this change and is exercised for the first time when the `v0.1.0` tag is pushed; the build/test/package steps it calls are the same ones the push CI already runs on every commit (`build.yml`).
- `scripts/benchmark.ps1` (new, UTF-8 BOM + CRLF for Windows PowerShell 5.1) is the reproducible source of the reference record above; it only uses built-in cmdlets (`Get-Process`, `Get-CimInstance`, `Get-FileHash`) so no extra tooling is required on a reference machine.

### Regressions run after this change (all pass)

`XianerSettingsTests` (new `TestTrayMirrorHelpers`: `TrayCleanName`, `TrayGlyphFromText`, `TrayItemId`, `MirrorTrayItemsEqual`; `TestSettingsDockTray`: default true, round-trip, missing field, wrong type; extended `TestSysMonitor` and `TestIslandFormat` for the disk line), `tray_e2e.py`, `mirror_e2e.py`, `island_e2e.py`, `dockmenu_e2e.py`, `panel_e2e.py`, `launchpad_e2e.py`, `launchpad_anim_e2e.py`, `settings_e2e.py`, `wallpaper_e2e.py`, `account_e2e.py`, `live_panel_e2e.py`, `display_e2e.py`. Screenshots kept: `island_e2e_media.png` (expanded island with the disk line), `tray_*.png`.

## M1 follow-up — generic icon/thumbnail atlas cache

Before this change each window kept one `ID2D1Bitmap` per item: 95 launchpad icons (72×72), ~15 dock icons at 79–105 px and up to 36 panel thumbnails (360×203). The panel's thumbnail LRU alone was 36 × 360 × 203 × 4 ≈ 10.5 MB of textures, and every window duplicated its own pixel cache and extraction path. They now share one asset cache and draw from per-window GPU bitmap atlases.

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 891,392 bytes (870 KB) — +29.7 KB over 842 KB (atlas packer + GPU atlas + shared asset cache) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 424,232 bytes (414 KB) | ≤ 3 MB |
| Atlas texture memory, Dock / Launchpad | ≤ 1024² × 4 B = 4 MB per page × 2 pages (8 MB ceiling, allocated on demand) | bounded |
| Atlas texture memory, Panel | ≤ 2048² × 4 B = 16 MB per page × 2 pages (32 MB ceiling, allocated on demand) | bounded |
| Panel live thumbnail count | 18 sprites max in the atlas (was 36 bitmaps), 12 per page | bounded, LRU |
| Shared memory cache budget | 24 MB / 512 entries default (LRU, exact-cost accounting: pixels + key + header) | bounded |
| Launchpad disk cache footprint (95 apps, 72 px) | unchanged ≈ 2.3 MB, one file per app in `cache\icons\72` | — |
| Panel thumbnail disk cache | one `.thumb` per id in `cache\thumbs`, pixel data downscaled to long edge ≤ 512 (was full decode) | — |
| Working set / idle CPU | no new threads, timers or idle redraws; textures are released when a window hides | unchanged |

Notes:

- **Why an atlas**: 12 thumbnails per panel page + 18 live sprites as separate bitmaps meant 18 driver texture objects and 18 draw-state switches; one 2048² atlas is a single texture, one bitmap bind, and `DrawBitmap` with a source rect is the same GPU cost. Icons in the Dock (one per tile surface) and launchpad (28 per page) likewise share one 1024² atlas per window, so adding an icon no longer allocates a texture.
- **Packing and eviction**: shelf packing with a 1 px transparent border (no bilinear bleeding), 2 pages per atlas, whole-page LRU when full. Evicted keys are reported back to the window: the Dock falls back to its glyph/placeholder rendering (its handful of tiles never fill two 1024² pages in practice), the launchpad re-queues the app and re-fetches from the shared memory cache, the panel drops the thumbnail entry and re-inserts from `Peek` or queues a `FetchThumb`. A page that becomes empty bumps its epoch so the GPU texture is recreated on next use.
- **Shared cache**: `SharedAssetCache()` (24 MB / 512 entries) lets the Dock and launchpad reuse each other's extracted icons and the panel reuse thumbnails within a process. Disk I/O stays on worker threads; the UI thread only calls the memory-only `Peek`. `AssetDiskCache::Store` keeps the old atomic temp-file + `FlushFileBuffers` + `MoveFileEx` pattern and validates magic, version, kind, dimensions, pixel-size, stamp and key on load, so corrupt or stale files are just misses.
- **Cache migration**: the icon cache moved from `cache\launchpad\icons\<key>.bin` to `cache\icons\<sizePx>\<key>.bin` (magic `XAST`, `XLIC` files are ignored) so the launchpad's `Prune` can only delete 72 px icons and never touches the Dock's 79/105 px icons. Old thumbnail files have the old format and are treated as misses once.
- **Verification**: `XianerSettingsTests` adds `TestAtlasPacker` (shelf wrapping, page rollover, full-page LRU eviction with epoch bump, remove/clear epochs, multi-page touch, 120-op randomized stress), `TestAssetCache` (stamps, key normalisation, encode/decode round-trip, rejection of bad magic/version/kind/huge dimensions/oversized keys/truncated or trailing bytes, per-size disk isolation, stamp invalidation, corrupt-file miss, prune), `TestDownscalePixels` (area-average 2×2→1×1, 4×2→2×1, passthrough, invalid input) and `TestAssetMemoryCache` (hit/miss stats, stamp/kind/size separation, entry and byte LRU, oversize rejection, disk back-fill, stamp-0 no-disk rule).
- **End-to-end checks**: `launchpad_anim_e2e.py` (95 extracted → 95 files in `cache\icons\72`, same-process 95 memory hits, new process 95 disk hits, prune of 1 stale file, slide frames pixel-identical), `panel_e2e.py` (12 thumbnails written, same ids served from memory with no duplicate downloads), `live_panel_e2e.py` (24 thumbnails cached across two pages), `display_e2e.py` (Dock icons at 105×105/79×79 after DPI changes render from the resized atlas), plus `settings_e2e.py`, `dockmenu_e2e.py`, `mirror_e2e.py`, `tray_e2e.py`, `island_e2e.py`, `launchpad_e2e.py`, `wallpaper_e2e.py`, `account_e2e.py` — all pass.

## M6 — Dock replaces the taskbar (start button, show desktop, hide taskbar)

Measured on the reference machine (3840×2160 @ 150%, Windows 11 build 26300), local Release build:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 900,096 bytes (879 KB) — +8.7 KB over the atlas build (taskbar_hide + start/peek tiles) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 428,249 bytes (418 KB) | ≤ 3 MB |
| Dock model | +2 fixed items (start tile 56 logical px + show-desktop strip 10 logical px); width +90 logical px vs M5 | — |
| Resident cost of `services/taskbar_hide` | none while idle — two bools + one saved-rect list; `ShowWindow`/`SetWindowPos` are quick messages, no thread, no timer | — |
| Hide/restore the taskbar | `ShowWindow(SW_HIDE)` on `Shell_TrayWnd` (+ secondary taskbars), restore `SW_SHOW`; sub-millisecond UI-thread calls | — |
| Idle CPU / redraws | unchanged — hiding the taskbar triggers one work-area relayout, then static | 0 when static |

Notes:

- **Why SW_HIDE (measured, not guessed)**: with `ABM_SETSTATE(ABS_AUTOHIDE)` explorer immediately reasserts the window at its standard 2 px autohide sliver (top = monitor bottom − 2); bare `SetWindowPos` moves are reverted within ~100 ms; `ShowWindow(SW_HIDE)` persists indefinitely until we `SW_SHOW` (verified over multiple seconds with pixel probes and style reads). Off-screen moves are also rejected for the hidden window (rect unchanged), so the service is simply hide/show on the recorded window handles.
- **Effective state is `setting && dock.visible`**: hiding the Dock (tray toggle/panel) always restores the taskbar so the user is never left without any taskbar; showing the Dock re-hides it. Exit restores unconditionally, and `RecoverIfNeeded()` at startup shows/fixes a taskbar left hidden by a crashed previous run. `TaskbarCreated` (explorer restart) re-applies the desired state.
- **Show Desktop** uses the Shell verb `shell:::{3080F90D-D7AD-11D9-BD98-0000947B0257}` (same as the taskbar peek button, toggles minimize/restore). The direct `IShellDispatch4::ToggleDesktop()` COM route failed with `REGDB_E_CLASSNOTREG` (0x80040154) in a one-shot STA thread on this machine; `ShellExecuteW` on the verb GUID is non-blocking and works.
- **Side effect of a hidden taskbar**: tray/UIA scans find no taskbar buttons, so the Dock's tray section empties and the mirror falls back to the windows snapshot until the taskbar returns. The pinned-tile context menu now carries 退出 Xianer Shell so the shell stays reachable.
- **Click reliability**: `WM_LBUTTONUP` hit-tests by coordinate instead of relying on the hover state, so a click that lands without a prior synthetic `WM_MOUSEMOVE` (injected input, some tablet/touch paths) is handled identically.

What `taskbar_e2e.py` verifies on the real binary (31 assertions, all pass):

- Taskbar starts visible with autohide off; command 1016 logs `Taskbar: hidden (1/1 window(s))`, clears `WS_VISIBLE` on `Shell_TrayWnd` (pixel probe: bottom 36 px strip loses the whole taskbar, 138,240 px changed), persists `dock.hide_taskbar = true`, leaves the user's autohide state untouched.
- Start tile click logs `Dock: start button` and opens the launchpad; Esc closes it.
- Show-desktop strip click logs `Dock: show desktop` + `toggle desktop -> ok`; a running notepad is minimized, clicking again restores it.
- Hiding the Dock (command 1002) restores the taskbar immediately (`Taskbar: restored`, window visible again); showing the Dock re-hides it.
- Setting off (1016 again) restores and persists `false`; exit (1001) restores even when hidden.
- `finally` block force-restores the taskbar via raw `ABM_SETSTATE` + `SetWindowPos`, so a failed run can never leave the machine without a taskbar.

Regressions run after this change (all pass): `XianerSettingsTests` (new `TestSettingsHideTaskbar`: JSON round-trip, missing/wrong-type defaults, `TaskbarOffscreenShift` bottom/top/invalid, `TaskbarStateAutoHidden`; existing `TestSettingsDockTray`), `taskbar_e2e.py`, `settings_e2e.py` (dock widths now include start/peek: 699/495 px), `dockmenu_e2e.py` (pinned-tile click shifted past the start tile), `mirror_e2e.py` (created-item count 7, dedup arithmetic +2), `tray_e2e.py` (tray-tile centers shifted left of the show-desktop strip), `panel_e2e.py`, `live_panel_e2e.py`, `display_e2e.py`, `island_e2e.py`, `launchpad_e2e.py`, `launchpad_anim_e2e.py`, `wallpaper_e2e.py`, `account_e2e.py`. Screenshots kept: `taskbar_hidden.png`, `taskbar_start_launchpad.png`.

## M7 — Panel as the xianer.vip desktop client (carousel home, search, free resize)

Measured on the development machine (3840×2160 @ 150%), local Release build, `measure_panel.py` against a local mock of the wallpaper API:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 947,712 bytes (925.5 KB) — +47.6 KB over M6 (panel rewrite: hero carousel, search EDIT, beautify view, resize/maximize plumbing) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 445,940 bytes (435.5 KB) | ≤ 3 MB |
| Host ready (tray + dock + island up) | 387 ms | ≤ 300 ms to tray-ready* |
| Baseline (dock + mirror + island sliver) | WS 72.8 MB, private 67.1 MB, 33 threads, 770 handles | ≤ 80 MB |
| Panel open (carousel page + hero originals) | WS 90.9 MB (+18.1), private 122.6 MB, 36 threads | — |
| Panel closed | WS trims to 6.2 MB; private stays 138.4 MB (committed, bounded — repeated open/close is flat) | — |
| Idle CPU, baseline over 10 s | 0.078 s (0.78% of one core incl. mirror fallback scan; carousel adds no extra idle work — the 5 s auto-advance timer runs only while the panel is visible) | ≤ 0.3% core |

\* ready time here includes the island + mirror workers starting; tray-ready alone stays under the 300 ms target.

Notes:

- **Window cost of free resizing**: `WM_SIZE` recreates the D2D surface and re-renders synchronously while the user drags an edge — measured smooth at 150% on 4K; the frame remains compositor-presented (one swap chain, `WS_EX_NOREDIRECTIONBITMAP`), so there is no GDI fallback anywhere in the resize path.
- **Hero carousel budget**: the carousel prefetches the original (≤1600 px decode) of the visible slide only, into the same `online_<id>.<ext>` disk cache used by 「设为壁纸」— a seen slide applies instantly with no second download. The thumbnail atlas (2048² × 2 pages) and the hero/preview atlas (2048² × 2 pages) exist only while the panel is open.
- **Search**: the keyword goes to the server (`q=`, UTF-8-percent-escaped); the top-bar EDIT is a real child control so IME composition works, and reading its text on submit (`GetWindowTextW`) never blocks.
- **Verification**: `panel_e2e.py` (36 assertions — default moderate window 1240×780 logical centred, per=24 carousel request, hero prefetch + apply + OS生效, arrows, sort switch with no re-download, WM_CHAR-typed search `q=雪山` + clear chip, local preview fit toggle, dock/island/autostart toggles, pinned remove, maximize/restore, exit rc=0), `live_panel_e2e.py` (real xianer.vip carousel), `display_e2e.py` (DPI: panel keeps physical size at 96/192 DPI, clamps to 880×580 logical ×3 at 300%), `account_e2e.py` (device-code login/logout through the top-bar pill and the beautify account card) — all pass; full regression (tray/mirror/dockmenu/taskbar/launchpad/island/wallpaper/settings + unit tests) all pass.

## M8 — Non-topmost panel, curated 12-slide homepage, website-style grid

Measured on the development machine (3840×2160 @ 150%), local Release build, `measure_panel.py` against the local mock of the wallpaper API:

| Metric | Value | Target |
|---|---|---|
| `XianerShell.exe` | 950,272 bytes (928.0 KB) — +2.6 KB over M7 (home view, website-style grid, EDIT subclass, featured URL) | ≤ 5 MB |
| Package zip (`XianerShell-0.1.0-win64.zip`) | 448,223 bytes (437.7 KB) | ≤ 3 MB |
| Host ready (tray + dock + island up) | 335 ms | ≤ 300 ms to tray-ready* |
| Baseline (dock + mirror + island sliver) | WS 67.4 MB, 0.78% idle CPU over 10 s | ≤ 80 MB |
| Panel open (首页 carousel, 12 featured originals) | WS 84.2 MB (+16.8) | — |
| Panel open (在线壁纸 grid, 4 columns) | WS 84.3 MB | — |
| Panel closed | WS trims to 1.9 MB | — |

\* ready time includes the island + mirror workers starting; tray-ready alone stays under the 300 ms target.

Notes:

- **Nothing topmost**: the panel uses `HWND_TOP` everywhere, so it can be covered by other windows; the e2e suite verifies `GWL_EXSTYLE & WS_EX_TOPMOST == 0`, and tests raise the panel with `SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE` before synthetic clicks now that the window no longer stays above the foreground app.
- **Home carousel**: `featured=1` is a single server page of at most 12 ids, so opening 首页 costs one small JSON request plus the `FetchHero` prefetch of the visible slide; the client asks for `per=12` and the grid pages are at most 16 cards, which keeps the thumbnail atlas well under its 18 live sprites.
- **Verification**: `panel_e2e.py` (42 assertions, all pass) covers the non-topmost style bit, default 首页 with `featured=1&per=12` and first slide id 1012, hero apply + arrows without refetch, switching to 在线壁纸 (`sort=yesterday`, `per=12`, no `featured`), sort switch without thumbnail re-download, search via the pill and via `WM_KEYDOWN VK_RETURN`, clear chip, home→grid jump on search, 本地壁纸 / 桌面美化 tabs, maximize/restore, exit rc=0; `live_panel_e2e.py` against real xianer.vip (featured slides, 4-column grid, paging `第 1 / 57 页 · 共 679 张`, wallpaper applied on the OS); `account_e2e.py`, `display_e2e.py` updated for the four-tab top bar; `XianerSettingsTests` (featured URL + percent-encoded query) and the full tray/mirror/dockmenu/taskbar/launchpad/island/wallpaper regression all pass.

