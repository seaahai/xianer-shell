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
