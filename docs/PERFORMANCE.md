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
