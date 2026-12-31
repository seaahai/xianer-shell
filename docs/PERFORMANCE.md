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

M0 (tray-only skeleton) is expected to be ~1–2 MB exe and < 15 MB working set; it will be recorded here once the first CI artifact exists.
