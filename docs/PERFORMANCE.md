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
