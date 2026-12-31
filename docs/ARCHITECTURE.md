# Architecture

## Goal

A desktop shell that is **smoother and lighter than comparable shells** while covering the features people actually use: wallpaper, account, Dock, launchpad, taskbar mirroring, dynamic island, a few widgets.

## Hard rules

| # | Rule | Why |
|---|---|---|
| 1 | UI thread never blocks | A 20 ms block on the UI thread is a dropped frame and, with global input hooks, visible mouse lag |
| 2 | GPU-only rendering: D3D11 + Direct2D → DirectComposition | GDI/GDI+ software rasterization is the single largest CPU cost in shells |
| 3 | Animation = compositor property changes | Offsets, scale, opacity on a visual cost no rasterization |
| 4 | Static means static | No redraw when nothing changed; idle CPU is noise, not work |
| 5 | No third-party runtime (WebView2 / Node / mpv / Electron) | Runtime footprint and startup latency |
| 6 | Blocking work lives off the UI thread, event-driven | UI Automation, icon extraction, HTTP, audio capture |
| 7 | One process, threads only | Process count and IPC cost; a wedged helper should not exist |

## Process and thread model

Single process `XianerShell.exe`:

| Thread | Responsibility |
|---|---|
| UI thread | Window messages, DirectComposition tree updates, input, frame scheduling |
| UIA thread (STA) | Taskbar / shell automation, diff-based, cancellable and restartable on explorer restart |
| Worker pool | Icon extraction, HTTP, thumbnail decoding, disk cache |
| Audio thread | WASAPI loopback capture, FFT → spectrum ring buffer |
| Wallpaper thread | Static wallpaper decode / dynamic wallpaper playback (Media Foundation) |

Rules: only the UI thread touches windows and visuals. Results from other threads arrive as queued messages carrying immutable snapshots.

## Rendering pipeline (from M1)

```
D3D11 device (per adapter, WARP fallback)
  └─ D2D1 device context (per-thread, cached)
       ├─ rounded rect / text (DirectWrite, cached layouts) / bitmap atlases
       └─ DXGI swap chain or DComp surface
DirectComposition visual tree
  ├─ Dock visual (one per monitor)
  ├─ Island visual
  ├─ Widget visuals
  └─ Panel visuals (launchpad, settings, wallpaper library — created on open, released on close)
```

- Each surface is a DComp visual with its own transform/opacity; hover grow, fades and slides are `SetTransform`/`SetOffset`/`SetScale`/`SetOpacity` + a single `Commit`. The dock follows this today: glass bar = one surface, each icon tile = one surface rasterized once, hover magnification = `SetTransform` only.
- Text and icons are cached as atlases; no per-frame glyph layout. App icons are extracted with `IShellItemImageFactory` on a worker STA thread and uploaded to a D2D bitmap on the UI thread via a posted message.
- Glass: Win11 uses DWM system backdrop (`DWMWA_SYSTEMBACKDROP_TYPE`); Win10 uses a translucent solid tint. No screen-grab blur.
- Frame loop: a timer-driven scheduler (`SetTimer` ~16 ms) that only runs while an animation or a live widget (e.g. spectrum) is active and kills itself when settled. It moves transforms, never re-rasterizes.

## Feature designs

### Settings

- One JSON file: `%LOCALAPPDATA%\XianerShell\settings.json` (UTF-8, no BOM, human-editable). `src/core/json.{h,cpp}` is a small in-house DOM (ordered objects, depth-limited parser, stable pretty-printer), so no third-party library is linked and the file stays diff-friendly.
- Schema (v1): `dock.visible`, `dock.items[] { name, target }` (empty = built-in defaults), `wallpaper { source: none|local|online, path, fit: fill|fit|stretch|center|tile }`. Unknown keys are ignored, missing or mistyped fields keep their defaults, unknown enum values fall back, item lists are capped at 64 entries.
- Writes are atomic: serialize → temp file in the same directory (`FILE_FLAG_WRITE_THROUGH`) → `FlushFileBuffers` → `MoveFileEx(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`. A crash leaves either the old or the new file, never a torn one.
- A corrupt or oversized (> 256 KB) file is renamed to `settings.json.bak` and defaults are written fresh; the user's original is never silently overwritten.
- I/O runs on the UI thread only because the file is ~150 bytes: load happens once at startup, saves are coalesced by a single 300 ms one-shot timer and flushed on exit. Nothing on a hot path touches the disk.
- `XianerSettingsTests` (CTest, run in CI after the build) covers JSON accept/reject cases, sanitising, round-trip, atomic replace, missing file and corrupt-file recovery.

### Account

- Device-code flow: client requests a code, opens the system browser at `xianer.vip` authorization page, polls the token endpoint. No embedded browser runtime.
- Token in Windows Credential Manager (DPAPI-encrypted), never plain JSON.
- VIP status, favorites, library and download quota come from REST endpoints.
- WebView2 is not used at all; a payment page opens in the system browser.

### Wallpaper

- Static: `services/wallpaper` runs `IDesktopWallpaper` (`SetPosition` + `SetWallpaper(nullptr, path)`) on a single background worker thread; the UI thread only posts the latest request (older pending ones are dropped). The tray menu offers "选择本地壁纸…" (system `IFileOpenDialog`) and a five-way fit submenu (fill / fit / stretch / center / tile); the applied `{ source, path, fit }` is written back to settings through the debounced store, and tray notifications report success or the failure reason. On startup a saved local wallpaper is re-applied in the background only when the OS reports a different current wallpaper.
- Online library: paginated REST from xianer.vip (`/wp-json/xianer/v1/wallpapers`, added in the site theme); thumbnails decoded on the worker pool into a bounded LRU bitmap cache (GPU textures, released on memory pressure), originals downloaded to `%LOCALAPPDATA%\XianerShell\cache\wallpapers` before being applied.
- Dynamic wallpaper is a post-v0.1 item; when added it decodes through Media Foundation into a D3D11 texture rendered behind desktop icons — no bundled player binary.

### Taskbar mirroring (UIA)

The expensive part in naive shells is polling UI Automation on the UI thread every few hundred ms. Design:

- A dedicated STA thread owns all UIA objects.
- Triggers: `SetWinEventHook` (window create/destroy/name change) coalesced with a debounce, plus a low-frequency fallback (≥ 2 s). No per-380 ms full `FindAll`.
- Each automation call has a timeout budget; results are diffed against the previous snapshot; only a changed list is posted to the UI thread.
- On explorer restart (`TaskbarCreated`), the UIA thread drops its cache and rebuilds.
- When the system taskbar is hidden, the Dock uses pinned apps + `EnumWindows`, which is effectively free, and UIA is not started at all.

### Launchpad

- Native D2D grid; icons from `IShellItemImageFactory` on the worker pool, disk-cached by path + size, uploaded as an atlas when opened.
- Open → build visual tree; close → release it. No permanent memory cost.
- Hover scaling and paging are compositor transforms.

### Dynamic island

- One visual, three shapes (sliver / capsule / expanded). Morph via animated width/height/corner-radius; content is only re-laid out when expanded.
- Media info via SMTC (`GlobalSystemMediaTransportControlsSessionManager`), no polling while idle.

### Audio spectrum

- WASAPI loopback in event-driven mode (`SetEventHandle` on the audio client), not a 6 ms sleep loop.
- FFT only while signal is above silence threshold; writes into a lock-free ring buffer.
- Render capped at 60 fps and only while sound is present; when silent the widget renders one blank frame and stops.

## Module map

```
src/app        lifecycle, single instance, message loop, command routing
src/platform   Win32 wrappers: log, tray, DPI, DWM backdrop, WinEvent hook, registry
src/core       D3D11/D2D device, DComp tree, text/icon atlases, animation scheduler
src/shell      dock, island, launchpad
src/widgets    clock, system monitor, spectrum
src/audio      WASAPI loopback, FFT
src/services   http, wallpaper, account, settings, icon cache, taskbar mirror
res            manifest, icon, version info
```

Dependency direction: `app → shell/widgets/services → core → platform`. `platform` never depends on UI modules.

## Licensing guardrails

- MIT/Apache-2.0-compatible dependencies only (WIL, DirectX-Headers, stb, nlohmann/json, etc.).
- Do not copy code from GPL projects (TranslucentTB and similar) or from closed-source shells.
- Reference material may be read for behaviour, but implementations are original.
