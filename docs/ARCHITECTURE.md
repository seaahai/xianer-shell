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
| UI thread | Window messages, DirectComposition tree updates, input, DirectWrite drawing, frame scheduling |
| Panel worker (MTA, process-lifetime) | Wallpaper library HTTP, thumbnail decode (WIC), original download; starts with the first panel, parked (not joined) on hide, tasks invalidated by generation counters |
| UIA thread (STA, taskbar mirror) | Owns every UI Automation object; scans the system taskbar, diffs snapshots, invokes buttons on click; runs only while the Dock is visible |
| Dock icon worker (STA) | `IShellItemImageFactory` extraction for pinned and mirrored tiles; persistent, token-based job queue so list changes never restart the thread |
| Launchpad icon worker (STA) | Start-menu icon extraction into an in-process pixel cache and a per-app disk cache (`cache\launchpad\icons`, atomic writes, prune of stale entries) |
| Wallpaper thread (STA) | Static wallpaper apply via `IDesktopWallpaper` |
| Media session monitor (MTA) | WinRT `GlobalSystemMediaTransportControlsSessionManager`; 1 Hz poll of the current session, posts only on change; handles previous / play-pause / next commands; runs only while the island is shown |
| Audio spectrum thread (MTA) | WASAPI loopback capture on the default render endpoint (event-driven), 1024-point FFT → 20 bands, posts only when bands change; runs only while the island is shown |

Rules: only the UI thread touches windows and visuals. Results from other threads arrive as queued messages carrying immutable snapshots.

## Rendering pipeline (from M1)

```
Shared GpuCore (one per process, created lazily on the UI thread)
  ├─ D3D11 device + immediate context (WARP fallback)
  ├─ DXGI factory
  ├─ D2D1 device ── per-window ID2D1DeviceContext (Renderer)
  └─ DirectComposition device ── one target/root visual per window (Renderer)
       ├─ Dock window: glass bar surface + one surface per icon tile
       ├─ Island window: one surface (renderer created on show, released + trimmed on hide)
       └─ Panel visual tree (settings + wallpaper browser, created on open, released on close)
```

- **One GPU device, many windows.** The expensive part of a shell's graphics stack is the device (driver allocations, shader/pipeline caches, internal driver threads), not the surfaces. `core/renderer.h` therefore splits the stack in two: a process-wide `GpuCore` (D3D11 + DXGI + D2D device + DComp device) created on first use and shared, and a per-window `Renderer` that only owns a D2D device context, a composition target and a root visual. Opening the settings panel used to cost a second D3D11 device (~16 MB private, +18 threads); with the shared core it costs one device context (~1.5 MB, no new threads). The dock keeps its renderer for its whole lifetime; the panel creates and drops its renderer on every open/close.
- Each surface is a DComp visual with its own transform/opacity; hover grow, fades and slides are `SetTransform`/`SetOffset`/`SetScale`/`SetOpacity` + a single `Commit`. The dock follows this today: glass bar = one surface, each icon tile = one surface rasterized once, hover magnification = `SetTransform` only.
- Text: DirectWrite through `core/text`, one cached `IDWriteTextFormat` per (size, weight, alignment, wrapping) combination — no per-frame layout objects, single-line labels truncated with an ellipsis. Panels are redrawn only on input, data arrival or resize; nothing redraws while idle.
- App icons are extracted with `IShellItemImageFactory` on a worker STA thread and uploaded to a D2D bitmap on the UI thread via a posted message.
- Glass: Win11 uses DWM system backdrop (`DWMWA_SYSTEMBACKDROP_TYPE`); Win10 uses a translucent solid tint. No screen-grab blur.
- Frame loop: a timer-driven scheduler (`SetTimer` ~16 ms) that only runs while an animation or a live widget (e.g. spectrum) is active and kills itself when settled. It moves transforms, never re-rasterizes.
- **DirectComposition stacking gotcha**: `IDCompositionVisual::AddVisual(visual, insertAbove, nullptr)` — as observed on this stack, the visual added *earlier* ends up on top (a later `AddVisual(..., TRUE, nullptr)` is drawn behind it). The launchpad therefore creates its two page surfaces before the chrome surface so tiles render above the panel background; the dock explicitly re-inserts its background with `AddVisual(bg, FALSE, nullptr)` after rebuilding it.

## Feature designs

### Settings

- One JSON file: `%LOCALAPPDATA%\XianerShell\settings.json` (UTF-8, no BOM, human-editable). `src/core/json.{h,cpp}` is a small in-house DOM (ordered objects, depth-limited parser, stable pretty-printer), so no third-party library is linked and the file stays diff-friendly.
- Schema (v1): `dock.visible`, `dock.items[] { name, target }` (empty = built-in defaults), `wallpaper { source: none|local|online, path, fit: fill|fit|stretch|center|tile }`, `island { visible }`, `account { linked, name, vip_level, vip_expire, vip_checked_at }` (a cache for the UI only — the token itself never goes into JSON). Unknown keys are ignored, missing or mistyped fields keep their defaults, unknown enum values fall back, item lists are capped at 64 entries.
- Writes are atomic: serialize → temp file in the same directory (`FILE_FLAG_WRITE_THROUGH`) → `FlushFileBuffers` → `MoveFileEx(MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`. A crash leaves either the old or the new file, never a torn one.
- A corrupt or oversized (> 256 KB) file is renamed to `settings.json.bak` and defaults are written fresh; the user's original is never silently overwritten.
- I/O runs on the UI thread only because the file is ~150 bytes: load happens once at startup, saves are coalesced by a single 300 ms one-shot timer and flushed on exit. Nothing on a hot path touches the disk.
- `XianerSettingsTests` (CTest, run in CI after the build) covers JSON accept/reject cases, sanitising, round-trip, atomic replace, missing file and corrupt-file recovery.

### Settings panel

- `src/shell/panel_window.{h,cpp}`: one borderless `WS_POPUP | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW` window, 780×700 logical px, centred on the work area and scaled by `GetDpiForWindow`. The window and class exist for the life of the process; the renderer, swap chain and bitmaps only exist while the panel is open. The title strip is `HTCAPTION` (drag by empty space), Esc or × hides it.
- One pass per frame: draw every control into the composition swap chain and record its hit rectangle in `hots_`; `WM_MOUSEMOVE` only triggers a redraw when the hovered index changes; `WM_LBUTTONUP` looks the point up in `hots_` and dispatches `Execute(action, param)`. There is no child-window tree and no layout engine — a 30-line hit table replaces both.
- Views: **Settings** (Dock toggle, pinned items with a per-row remove button, "+ 添加应用…" through `IFileOpenDialog`, local wallpaper picker, "浏览在线壁纸 →", five fit presets, current wallpaper summary) and **Library** (sort tabs, 4×3 card grid, paging, status line, retry on error). Every action goes back to `App` through `PanelActions` callbacks, and `App` mutates the model, persists it and calls `Refresh()` — the panel never owns state that outlives it.
- Hiding drops the D2D context, swap chain and thumbnails, cancels jobs by bumping the page generation, and calls `SetProcessWorkingSetSize(-1, -1)` once so the pages the panel touched are handed back to the OS. The panel worker thread is process-lifetime: it starts with the first open and stays parked on its queue (no join on hide) so repeated open/close never pays thread creation. Committed memory stays (≈ +1.5 MB after a Settings visit, ≈ +10 MB after a Library visit, bounded — repeated open/close cycles are flat).

### Account

- Device-code flow (`src/services/account.{h,cpp}`): `POST /wp-json/xianer/v1/device/code` returns `{ device_code, user_code, verification_uri, interval, expires_in }`; the client opens `verification_uri?code=USER_CODE` in the system browser (`ShellExecute`; `XIANER_NO_BROWSER` suppresses it in tests) and polls `POST /device/token { device_code }` → `pending | approved(token) | expired | denied`. The panel runs the state machine (`Idle → Requesting → Waiting`), keeps a `loginGen_` generation so stale results are dropped, and never blocks the UI thread (WinHTTP on the panel worker).
- Token: Windows Credential Manager (`CredWriteW`/`CredReadW`/`CredDeleteW`, target `XianerShell/account-token`, generic credential, local machine persistence — DPAPI-encrypted), never plain JSON. On startup, `account.linked = true` with no credential is treated as logged out.
- `GET /wp-json/xianer/v1/me` (Bearer) returns `{ id, name, vip_level, vip_expire }`; refreshed at most every 6 hours (`vip_checked_at`). Logout deletes the credential and posts `/device/revoke`.
- Server: `wp-content/themes/xianer/inc/device-auth.php` (loaded from `functions.php`) registers the four public REST routes, stores `{ status, user_code, user_id, token, expires }` in a transient keyed by a hash of the device code (10 min TTL, 5 s polling interval, 30 code requests per IP per hour), hands out the bearer token once on approval, validates it per request via user meta (`xianer_device_<sha256 prefix>`, 90-day cleanup), and renders the `/device` authorization page (login link when logged out, approve/deny form with nonce, no theme dependency beyond WordPress APIs).
- WebView2 is not used at all; a payment page opens in the system browser.

### Wallpaper

- Static: `services/wallpaper` runs `IDesktopWallpaper` (`SetPosition` + `SetWallpaper(nullptr, path)`) on a single background worker thread; the UI thread only posts the latest request (older pending ones are dropped). The panel and the tray menu both offer "选择本地壁纸…" / "选择本地图片…" (system `IFileOpenDialog`) and a five-way fit selector (fill / fit / stretch / center / tile); the applied `{ source, path, fit }` is written back to settings through the debounced store, and tray notifications report success or the failure reason. On startup a saved local wallpaper is re-applied in the background only when the OS reports a different current wallpaper.
- Online library: `services/online_library` owns the API contract — `GET /wp-json/xianer/v1/wallpapers?page=&per=12&sort=yesterday|newest|favs&orientation=landscape` returning `{ page, per, pages, total, items: [{ id, title, thumb, full, width, height }] }` (static images only, 360 px thumbnails, absolute URLs). The server side lives in the xianer.vip theme (`wp-content/themes/xianer/inc/wall-api.php`, wired from `functions.php`): a public REST route that reuses the site's existing attachment index (`xianer_filtered_attachment_ids(..., true, 'static')` + `xianer_get_attachment_posts`) so the app and the website always show the same catalogue. `XIANER_LIBRARY_BASE` overrides the host for tests against a local mock server.
- Panel worker: one MTA thread per open panel (HTTP through WinHTTP with system proxy and redirects, image decode through WIC) consuming a small job queue — `FetchPage`, `FetchThumb`, `DownloadFull` — and posting results back as a single `WM_APP` message. Every job carries a page/sort generation; late replies from an abandoned page or sort are discarded. Changing page or sort drops queued thumbnail jobs; an in-flight original download keeps running.
- Caches: thumbnails live on disk at `%LOCALAPPDATA%\XianerShell\cache\thumbs\<id>.thumb` and in a 36-entry `ID2D1Bitmap` LRU (a page is 12 cards, so paging back and forth re-downloads nothing); originals go to `%LOCALAPPDATA%\XianerShell\cache\wallpapers\online_<id>.<ext>` (written as `.part`, then `MoveFileEx`), and picking a cached wallpaper skips the network entirely. A download's result is applied by the same `WallpaperWorker` and recorded in settings as `source = "online"`.
- Dynamic wallpaper is a post-v0.1 item; when added it decodes through Media Foundation into a D3D11 texture rendered behind desktop icons — no bundled player binary.

### Dock and taskbar mirroring (UIA)

The expensive part in naive shells is polling UI Automation on the UI thread every few hundred ms. What is implemented (`src/services/taskbar_mirror.{h,cpp}`, `src/shell/dock_window.{h,cpp}`):

- **One STA thread** (`XianerShell.Mirror` hidden window) owns the `IUIAutomation` instance, the taskbar root element and every cached button element. The UI thread only receives "snapshot changed" messages and calls `Activate(id)`/`RequestRebuild()`, both non-blocking posts.
- **Triggers**: `SetWinEventHook` for `EVENT_OBJECT_CREATE..DESTROY` and `EVENT_OBJECT_NAMECHANGE` (window-level only), coalesced by re-arming a single 180 ms `SetTimer`; plus an 8 s fallback timer for anything that changes without a window event. Opening Paint is mirrored in ~180–250 ms; the fallback costs one ~30–50 ms scan per 8 s.
- **Reading the taskbar**: `ElementFromHandle(Shell_TrayWnd)` → `FindAll(Descendants, ClassName = "Taskbar.TaskListButtonAutomationPeer")` on Windows 11, `MSTaskListWClass` buttons on Windows 10. Each button yields `Name` (title; status suffixes like ` - N 个运行窗口` / ` - N running windows` / `已固定` / `Pinned` are stripped by `MirrorDisplayName`) and `AutomationId` (`Appid: <AUMID>` → id + icon source `shell:AppsFolder\<AUMID>`).
- **Timeouts and budget**: `IUIAutomation2::put_ConnectionTimeout(1500 ms)` / `put_TransactionTimeout(800 ms)` plus a 500 ms per-scan budget checked between buttons; an aborted scan keeps the previous snapshot.
- **Diff**: the new list is compared (`id`, title, icon source, order, mode) with the published snapshot; only a change increments the generation and `PostMessage`s the UI thread. The Worker logs one line per published snapshot with its duration; idle scans post nothing.
- **`TaskbarCreated`** (explorer restart): `App` forwards it to `RequestRebuild()`, the worker drops the root element, element cache and UIA instance and republishes.
- **Fallback**: when `Shell_TrayWnd` is missing/invisible or UIA is unavailable, the same thread enumerates top-level windows with `EnumWindows` (visible, titled, unowned, not tool/cloaked, not our own windows, `QueryFullProcessImageNameW` for the icon), sorted by exe + title for a stable order, and activates them with `AttachThreadInput` + `SetForegroundWindow` (click on the foreground window minimizes it). `XIANER_MIRROR_MODE=windows` forces this mode for tests.
- **Dock layout**: pinned items, then a 25 logical-px separator section (1 px line), then mirrored buttons whose display name does not match a pinned item (and whose exe path is not pinned). Each tile is its own surface; when the mirror list changes only the model is rebuilt — existing tiles keep their surface and bitmap, new tiles get one surface and one icon job, the background surface is re-inserted at the bottom of the visual tree. Removing a pinned app that is also on the system taskbar simply moves its tile into the mirrored section. Clicking a pinned tile launches it (`ShellExecute`); clicking a mirrored tile asks the mirror to invoke the real taskbar button (`LegacyIAccessible::DoDefaultAction`, fallback `InvokePattern`).
- **Lifecycle**: the mirror worker starts with the Dock and stops (thread joined, UIA released) when the Dock is hidden or the app exits; no UIA thread, no scans while hidden. Icon extraction runs on the Dock's persistent STA worker with a token-based queue (`IconJob{token, path, size}` → `WM_APP+100` → `OnIconReady(token)`), so list changes never re-extract pinned icons.
- **AppBar**: on show the Dock registers with `SHAppBarMessage(ABM_NEW)` and a callback message (`WM_APP + 101`). `UpdateAppBarPos()` asks for the strip with `ABM_QUERYPOS`, then sets `top = bottom - (bar height 84 + bottom margin 24) * dpiScale` and calls `ABM_SETPOS`; the window is laid out against the returned rect instead of the monitor rect, so maximized windows stop above it (162 px at 150% scaling on 3840×2160). `ABN_POSCHANGED` re-runs the query and layout; `ABN_FULLSCREENAPP` temporarily hides/restores the bar. Hiding or exiting sends `ABM_REMOVE` and the work area returns to the full monitor; `TaskbarCreated` (explorer restart) re-registers and rebuilds the mirror.
- **Context menus**: `WM_RBUTTONUP` → `HitTest(clientX, clientY)` → `DockContextTarget{running, name, id, path}` → `App::ShowDockContextMenu` → `TrackPopupMenuEx(TPM_RETURNCMD | TPM_RIGHTBUTTON)`. Running tile: `切换到窗口` (mirror `Activate`), `关闭窗口` (mirror `Close`). Pinned tile: `打开`, `从 Dock 移除`. Then a separator and `设置…`. Keyboard selection works (Down/Enter).
- **Closing a mirrored window**: Win11 taskbar buttons report explorer's PID, so `TaskbarMirror::Close(id)` resolves the real window on the mirror thread by trying, in order: the UIA element's native window handle (`get_CurrentNativeWindowHandle`), the AppUserModelID window property (`SHGetPropertyStoreForWindow` + `PKEY_AppUserModel_ID`), the packaged-app window (AUMID `Family_PubId!AppId` → WindowsApps install directory matched by name prefix and publisher suffix against `QueryFullProcessImageNameW`), and finally activating the button on its thread and taking the foreground or restored window. The resolved window is walked up with `GetAncestor(GA_ROOT)` and posted `WM_CLOSE`.
- **Auto-start** (`services/autostart`): `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`, value `XianerShell` = quoted exe path; the tray menu toggles it (`MF_CHECKED` when the stored command matches the current exe) and unit tests exercise the registry round-trip under a temporary value name.

### Launchpad

- `src/shell/launchpad_window.{h,cpp}`: `XianerShell.Launchpad`, `WS_POPUP | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW`, 1240×800 logical px, 7×4 grid (156×150 cells, 96 px icon box, 72 px icons), pager dots and a search hint. The window is created lazily and kept hidden; the renderer, surfaces and D2D bitmaps only exist while the launchpad is open — hiding releases them and calls `SetProcessWorkingSetSize(-1, -1)`.
- Apps come from `src/services/app_index`: Start-menu `.lnk` scan (`FOLDERID_Programs` + `FOLDERID_CommonPrograms`, depth ≤ 4, Startup folders skipped, uninstall/help/readme/update keywords filtered, case-insensitive de-duplication, sorted, capped at 240; `XIANER_START_MENU_DIR` overrides the directories for tests). Scans run when the launchpad is opened and are cached for 30 s.
- Typing filters in place (`WM_CHAR`, case-insensitive substring), ←/→/PageUp/PageDown/wheel page by 28 tiles (wrapping at both ends), Enter launches the first match, Esc clears the query first and hides on the second press, clicking a tile launches via `ShellExecute` and hides.
- **Surfaces**: one chrome surface (rounded panel, title, app count, search box, close button, pager dots, footer, empty-state text) and two full-window transparent page surfaces that draw only the 28 tiles of one page each. Because of the DirectComposition stacking order noted above, the two page surfaces are created before the chrome surface so tiles appear above the panel background (verified by pixel probes: a debug fill in a page surface shows full-bright only in that order). Hovering a tile repaints only the current page surface; hovering the close button or a dot repaints only the chrome surface.
- **Paging transition**: `SetPage` pre-renders the incoming page into the idle page surface off-screen, updates `page_`/hots/chrome, then `StartPageSlide(dir)` parks the incoming surface at `dir × 1240` logical px and arms a 15 ms timer for `kPageAnimMs = 220`. Each tick computes the eased progress (`LaunchpadEaseOutCubic`) and sets both surfaces' translation with `SetTransform` + one `Commit` — the slide is pure compositor work, zero rasterization. `dir = +1` (next, including last→first) slides the old page left and the new page in from the right; `dir = -1` mirrors it. Input is ignored while `animating_`; a new page request finishes the current slide instantly and starts the next. The pure helpers `LaunchpadEaseOutCubic` and `LaunchpadSlideOffsets` are unit-tested.
- **Icons**: a persistent STA worker (`XianerShell`-owned, started on first open, parked when idle) resolves each job in order: in-memory cache (keyed by path + source stamp) → disk cache → `ExtractShellItemImageFactory` via `ExtractShellIcon`; results are posted back on `WM_APP+400` and uploaded as `ID2D1Bitmap`s. `EnsurePageIcons` queues the current page first and then prefetches every other page (in next-page order), so a page slide always shows a fully populated incoming page; `OnIconReady` repaints the current page only when one of its own icons arrived (icons for other pages just fill the cache). `LaunchpadWindow::SetPage`/query changes bump `iconGen_` where needed so stale results are dropped.
- **Disk cache** (`src/services/icon_cache.{h,cpp}`): `%LOCALAPPDATA%\XianerShell\cache\launchpad\icons\<key>.bin`, key = FNV-1a 64 of the lower-cased source path (16 hex chars). File layout: magic `XLIC`, version, width, height, 64-bit source stamp (file size + last-write time mixed with FNV), path length + UTF-16 path, pixel byte count, BGRA premultiplied pixels. `Load` rejects wrong magic/version/size/stamp/path and treats corruption as a miss; `Store` writes a same-directory temp file, `FlushFileBuffers`, then `MoveFileEx(REPLACE_EXISTING)`; directories are created on demand. On every launchpad open the UI thread hands the current app list to the worker, which runs `Prune` to delete `*.bin` files whose keys are no longer in the Start menu. All file I/O stays on the worker thread. The worker logs one summary line whenever its queue drains: `Launchpad: icon worker (N memory hit(s), N disk hit(s), N extracted)`.
- Idle = no timer, no redraw; the only animation timer is the 220 ms page slide. Not yet: multi-monitor placement (the launchpad centres on the primary monitor's work area).

### Dynamic island

- `src/shell/island_window.{h,cpp}`: `XianerShell.Island`, `WS_POPUP | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`, top margin 10 logical px, horizontally centred on the primary monitor. Three states with fixed logical sizes:
  - **Sliver** 168×36: clock centred, small dot when media is playing.
  - **Capsule** 360×56: clock + date on the left, playing dot and media title/artist when a session exists.
  - **Expanded** 440×172: clock/date top-left, `CPU xx%  内存 xx%` and `↓ rate ↑ rate` top-right, media title/artist with three round buttons (previous at x = W−146, play/pause at W−98, next at W−50, y = 88, radius 17, 21 px hit radius), or "没有正在播放的媒体" when no session; bottom strip 20 rounded spectrum bars (y 121–160, alpha 0.22 baseline when silent).
- Interaction: `WM_MOUSEMOVE` promotes Sliver → Capsule; `WM_MOUSELEAVE` starts a 700 ms one-shot timer that collapses Capsule → Sliver (and a 5 s timer for Expanded). `WM_LBUTTONUP` on Sliver/Capsule promotes to Expanded; in Expanded, a hit on a media button posts `MediaCommand` and keeps the panel open, any other point collapses to Sliver. `WM_NCHITTEST` hit-tests the rounded capsule outline and returns `HTTRANSPARENT` outside, so the corners of the 440×172 window pass clicks through. Layout is drawn in logical coordinates under `SetTransform(Scale(s,s))`; the 1 Hz `kTimerClock` samples system stats only while Expanded and calls `Render()` only when the clock/stat strings actually changed. All state transitions are logged (`Island: state sliver -> capsule (360x56 logical)` …).
- Lifetime: the window and class exist for the life of the process; `Show()` creates the renderer, surface and DirectWrite text layer and starts the media + spectrum workers, `Hide()` kills timers, stops and joins both workers (`Media: monitor stopped`, `Spectrum: capture stopped`), destroys the renderer/surface, hides the window and calls `SetProcessWorkingSetSize(-1, -1)`. The `island.visible` setting drives startup visibility and the tray toggle.

### Media session and system monitor

- `services/media_session`: MTA thread (`winrt::init_apartment(multi_threaded)`) owns `GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get()` (retried every 10 s on failure), polls `GetCurrentSession()` once per second, reads playback status, `TryGetMediaPropertiesAsync().get()` title/artist and `SourceAppUserModelId()`, and posts `WM_APP+501` only when the snapshot (`present/playing/title/artist/app`) changed. `Command(Previous|PlayPause|Next)` maps to `TrySkipPreviousAsync` / `TryTogglePlayPauseAsync` / `TrySkipNextAsync`; the result is logged (`Media: command 2 -> ok`). `MediaTruncate` keeps titles/artists within the layout width.
- `services/sysmonitor`: `SystemMonitor::Sample()` computes CPU percentage from the `GetSystemTimes` delta (idle included in kernel time), memory from `GlobalMemoryStatusEx`, and network rates from `GetIfTable2` (interfaces `OperStatusUp`, excluding software loopback); `FormatNetRate` prints `0 B/s … GB/s`. Sampling happens only on the island's 1 Hz clock tick while Expanded.
- `services/spectrum`: `SpectrumCapture` (MTA thread) opens the default render endpoint with `AUDCLNT_SHAREMODE_SHARED | AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK` (IEEE float 32 only), fills a 1024-sample mono window, applies a Hann window and an in-place radix-2 FFT, folds the magnitude spectrum into 20 logarithmically spaced bands from 50 Hz to 12 kHz, maps peak amplitude in dB to 0..1 (−60 dB floor) and smooths with fast attack / 0.72-per-frame release. Publishing is throttled to 33 ms and only notifies when a band moved by more than 0.004. On capture timeout (no audio rendering) the bands decay by 0.55 per 120 ms, and once they reach zero the thread logs `Spectrum: silent, capture idle` and stops posting — the widget renders one blank frame and goes idle. A lost device is logged and the endpoint reopened. `SpectrumComputeBands` is a pure function covered by unit tests (impulse, tones, silence, invalid input).

## Module map

```
src/app        lifecycle, single instance, message loop, tray menu, command routing
src/platform   Win32 wrappers: log, paths, tray, file dialog, image decode, shell icons, shell icon extractor
src/core       shared GPU device + per-window renderer, DirectWrite text cache, JSON DOM, UTF-8 helpers
src/shell      Dock, dynamic island, settings panel, wallpaper browser, launchpad
src/services   settings store, wallpaper worker, HTTP, online wallpaper API client, account, taskbar mirror,
               start-menu index, launchpad icon disk cache, auto-start, media session (SMTC),
               audio spectrum (WASAPI loopback + FFT), system monitor (CPU / RAM / network)
res            manifest, icon, version info
```

Dependency direction: `app → shell/services → core → platform`. `platform` never depends on UI modules.

The clock, system monitor and audio spectrum live inside the dynamic island (`island_window` + `services/sysmonitor`, `services/spectrum`) rather than in separate widget windows; there is no `src/widgets` or `src/audio` directory.

## Licensing guardrails

- MIT/Apache-2.0-compatible dependencies only (WIL, DirectX-Headers, stb, nlohmann/json, etc.).
- Do not copy code from GPL projects (TranslucentTB and similar) or from closed-source shells.
- Reference material may be read for behaviour, but implementations are original.
