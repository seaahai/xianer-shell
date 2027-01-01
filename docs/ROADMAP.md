# Roadmap

## M0 — Skeleton (done)

- CMake + presets, CI on GitHub Actions, packaging script
- Single-instance host process, hidden message window, tray icon, log file
- Per-monitor-V2 DPI manifest, static CRT, no runtime dependencies yet

## M1 — Renderer + Dock icons + hover + wallpaper + settings (done)

- [x] D3D11/D2D/DirectComposition core; one surface/visual per element, rasterized once
- [x] Compositor-only hover magnification (transform animation, timer stops when settled)
- [x] App icon extraction on a worker thread (`IShellItemImageFactory`) and click-to-launch
- [x] Settings store: JSON, atomic replace, corrupt-file backup, debounced save (dock visibility/pins + wallpaper fields)
- [x] Settings panel and DirectWrite text rendering (toggles, Dock item management, wallpaper picker)
- [x] Generic icon/thumbnail atlas cache (`AtlasPacker` + `BitmapAtlas` GPU atlases with page LRU, shared `AssetMemoryCache` LRU + `AssetDiskCache`; Dock icons, launchpad icons and panel thumbnails all draw from atlases, disk cache keyed by source stamp, stale entries pruned)
- [x] Static wallpaper: local file to desktop via `IDesktopWallpaper`, tray picker and fit presets, applied on a worker thread
- [x] Online library backed by xianer.vip REST API, thumbnail cache (`/wp-json/xianer/v1/wallpapers`, disk + LRU thumbnails, original download)

## M2 — Account + Dock + taskbar mirroring

- [x] Device-code login in the system browser, token in Credential Manager, VIP status (client + xianer.vip `inc/device-auth.php`)
- [x] Dock: pinned apps, hover magnification on compositor, persistent token-based icon loader
- [x] Dock: running apps via taskbar mirroring, separator, de-duplication against pinned apps, click activates the real taskbar button
- [x] Taskbar mirroring on a dedicated STA thread with debounced WinEvent triggers, diff snapshots, UIA timeouts/budget, TaskbarCreated rebuild, EnumWindows fallback when the taskbar is hidden
- [x] AppBar support (reserve work area so maximized windows stop above the dock; steps aside for full-screen apps; unregisters when hidden)
- [x] Right-click context menus on dock items (open / remove pinned; switch to / close the running window) and a tray menu (launchpad, settings, wallpaper, dock/island visibility, auto-start, quit)
- [x] Notification-area (system tray) mirroring — system tray buttons (`SystemTray.*` glyph buttons and pinned app icons) are read on the same STA thread through the raw view and appended to the Dock behind a second separator; click invokes the real button through UIA, right-click opens the real tray button's own menu at its position, `dock.tray` toggles it; the clock lives in the dynamic island instead of being cloned, and scans pause while a taskbar menu / XAML popup is open

## M3 — Launchpad + dynamic island

- [x] Native launchpad grid with live search, keyboard/wheel paging, click/Enter launch
- [x] Launchpad: disk-cached icons across runs (`cache\launchpad\icons\<key>.bin`, source-stamp validation, stale-file pruning, neighbour prefetch)
- [x] Launchpad: compositor paging transition (220 ms ease-out slide of two full-window page surfaces via `SetTransform` + `Commit`, no rasterization mid-slide)
- [x] Dynamic island: sliver (168×36) / capsule (360×56) / expanded (440×172) shapes, hover and click transitions, rounded hit test
- [x] Media info via SMTC (`GlobalSystemMediaTransportControlsSessionManager`): title/artist, playing state, previous / play-pause / next commands

## M4 — Widgets + audio spectrum (rendered inside the dynamic island)

- [x] Clock (sliver + capsule + expanded), date line
- [x] System monitor: CPU % (`GetSystemTimes`), memory % (`GlobalMemoryStatusEx`), network ↓↑ rate (`GetIfTable2`), disk read/write rate (PDH `\PhysicalDisk(_Total)\Disk Read/Write Bytes/sec`, disabled gracefully when counters are missing)
- [x] Event-driven WASAPI loopback and FFT (1024-point, 20 log-spaced bands 50 Hz–12 kHz, 33 ms publish throttle)
- [x] Spectrum bars in the expanded island; silent decay then idle = no redraws / no notifications

## M5 — Polish and v0.1 release

- [x] Auto-start (HKCU `Run` value `XianerShell`, toggle in the tray menu)
- [x] Multi-monitor and per-monitor DPI: Dock/island monitor selection in the tray menu (`dock.monitor` / `island.monitor`, empty = follow primary, unknown device falls back to primary); AppBar reservation, layout and icon extraction follow the Dock's monitor and DPI; panel/launchpad open on the cursor's monitor, centred in its work area, with fit-to-work scaling; `WM_DPICHANGED` / `WM_DISPLAYCHANGE` handled in every window
- [x] Performance record on reference hardware and release workflow: `scripts/benchmark.ps1` measures the Release build (package sizes, idle CPU, working set, private bytes, threads, handles) and the result is recorded in `docs/PERFORMANCE.md`; `scripts/package.ps1` builds the installer-less zip; `.github/workflows/release.yml` builds, tests, packages and publishes a GitHub Release with the zip and its SHA-256 on every `v*` tag

## M6 — Dock replaces the taskbar

- [x] Start button on the Dock (vector 2×2 squares, leftmost tile): click toggles the launchpad
- [x] Show-desktop strip at the right edge of the Dock (like the taskbar's peek area): click toggles Show Desktop through the Shell verb (`shell:::{3080F90D-D7AD-11D9-BD98-0000947B0257}`, no input injection, no COM blocks on the UI thread)
- [x] Hide the real taskbar (`dock.hide_taskbar`, default off): tray menu 「隐藏系统任务栏（Dock 代替）」 and a panel toggle on the DOCK header row; `services/taskbar_hide` hides `Shell_TrayWnd`/`Shell_SecondaryTrayWnd` with `ShowWindow(SW_HIDE)` (autohide/移位被 explorer 立即还原，实测只有 SW_HIDE 持久) and restores on disable, on exit, and whenever the Dock is hidden (生效条件 = 设置开启 && Dock 可见); re-applied after explorer restart (TaskbarCreated) and display changes; startup recovery for a previous crashed run
- [x] Dock context menu gains 「退出 Xianer Shell」 so the shell stays reachable while the taskbar (and its tray icons) is hidden

## M7 — Panel as the xianer.vip desktop client

- [x] Panel redesigned around the website: three capsule tabs (在线壁纸 / 本地壁纸 / 桌面美化); the online view opens straight into a full-window hero carousel (original prefetch, 5 s auto-advance, arrows, per-slide 「设为壁纸」, sort pills, bottom dots)
- [x] Server-side keyword search (`q=` on `/wp-json/xianer/v1/wallpapers`, `wall-api.php`); client sends UTF-8-percent-escaped keywords from a real child EDIT control in the top bar; search results show a responsive card grid (columns 4–12) with a clear chip
- [x] Free-resizable window: `WS_OVERLAPPEDWINDOW` frame removed via `WM_NCCALCSIZE`, edge resizing through `WM_NCHITTEST` (6 logical px), 880×580 logical minimum via `WM_GETMINMAXINFO`, maximize button + double-click title bar, user size kept across re-opens, DPI change keeps physical size (clamped up to the logical minimum); default size is a moderate `min(1240×780, work/scale − 120)`
- [x] 桌面美化 view concentrates the settings: account card (device-code login state machine in the top bar), Dock / island visibility toggles, auto-start toggle, pinned-item management; 本地壁纸 view keeps the large preview, local picker and fit presets

## M8 — Panel polish: non-topmost, curated homepage carousel, website-style grid

- [x] Panel window is no longer topmost: every `SetWindowPos` (`ShowView`, `PlaceWindow`, `ApplyDpiChange`, `HandleDisplayChange`) uses `HWND_TOP`; `WS_EX_TOPMOST` removed from the window style, so the client behaves like a normal app window
- [x] Fourth capsule tab 「首页」; the panel opens on 首页 by default and the top bar reads 首页 / 在线壁纸 / 本地壁纸 / 桌面美化 (search pill and login pill stay)
- [x] 首页 carousel is exactly the 12 slides chosen in wp-admin: new `inc/wall-carousel.php` adds 设置 → 桌面端轮播 (wp.media picker, thumbnails, ↑↓ order, 12-item cap, option `xianer_carousel_ids`); `wall-api.php` gains `featured=1` (ordered selection, single page, fallback to the newest 12 static wallpapers, invalid/video/duplicate ids filtered); client `BuildLibraryUrl(..., featured)` and `dataMode_` request `featured=1&per=12` for 首页 and `per=12` for the grid
- [x] 在线壁纸 view now mirrors the xianer.vip website layout: fixed 4-column grid (`cols=4`, 24 px column gap, 20 px row gap), 16:10 cards, cover thumbnail, bottom gradient scrim with the title in white (`FitText` ellipsis), 「下载中…」 badge, gold hover outline, page/total status line (`第 x / y 页 · 共 n 张`)
- [x] Search box is a subclassed `EDIT`: Enter submits (`VK_RETURN`), CR/LF swallowed, Esc hides the panel; searching from 首页 switches to the 在线壁纸 grid
- [x] Tests: `wall-api` `featured` logic covered by an offline PHP stub (fallback, order, filtering, 12 cap, normal paging, `q`, sanitising); `settings_tests` asserts the `featured=1` and percent-encoded `q=` URLs; `panel_e2e.py` rewritten for 42 assertions (non-topmost style bit, default 首页, featured request, 12 dots, arrows, grid geometry, sort without re-download, search/clear, home→grid jump, Enter submit, local/beautify, maximize/restore, exit); `account_e2e.py`, `live_panel_e2e.py`, `display_e2e.py` updated for the new tab positions

## M9 — Shortcut opens the panel + per-item Dock / island appearance

- [x] Desktop shortcut runs `Xianer.exe --panel`: the first instance opens the panel (首页) right after startup; a second launch (shortcut clicked while the shell is already in the tray) finds the running host window and posts `WM_APP+5` so the existing instance calls `ShowSettings()` instead of starting a second process
- [x] 桌面美化: each desktop element (Dock, 灵动岛) now has its own appearance block — opacity 不透明 / 半透明 / 完全透明 (`dock.opacity` / `island.opacity`: 1.0 / 0.5 / 0.0; `clear` draws no background, icons and text stay) and 横向 / 纵向 position offsets (`dock.offset_x/offset_y`, `island.offset_x/offset_y`, 8 logical px per click, click the value to reset to 0, clamped to ±800 logical px and to the monitor by the window)
- [x] Settings JSON keeps the new fields under `dock` and `island` (unknown values fall back to opaque / 0); the shortcuts/tray path is unchanged otherwise
- [x] Local check: `XianerSettingsTests` passes; a click-through script on the Release build verifies Dock/island opacity chips, 横向/纵向 steppers and click-to-zero against `settings.json` and the live windows (`Dock: surface …`, `Island: surface …` in the log), `--panel` opens the panel at startup and a second launch logs `Another instance is running, asked … to open the panel (ok)`

## M10 — Minimal top bar, dynamic carousel count, quieter home view

- [x] Carousel count is no longer fixed at 12: `inc/wall-carousel.php` stores whatever the admin picks (cap raised to 60 as a safety net, default fallback stays the newest 12), `featured=1` returns all configured ids, and the client's dots/steps follow `items.size()` with adaptive dot spacing for long lists
- [x] Top bar is text-only: nav tabs, 登录 (no more `xianer.vip` suffix), search and window buttons carry no idle background; hover shows a faint highlight
- [x] Search: the gold 搜索 text is gone, the magnifier moved from the left to the right edge as the submit button, and the panel paints the query / placeholder (the EDIT child is only for keyboard and IME), fixing the invisible typed text under `WS_EX_NOREDIRECTIONBITMAP`
- [x] Window buttons: minimize / maximize / close at the top right; minimize suspends the hero timer and a tray click / second `--panel` launch restores the window
- [x] Home view: hero title removed, bottom keeps only the small `#id-xianer.vip` caption; 「设为壁纸」 switched from gold to a dark translucent pill with a hairline border

## M11 — Pure cover cards + wallpaper detail modal

- [x] Online grid cards are pure 16:10 covers: bottom scrim, title overlay, download badge and the click-to-download behaviour are gone; hovering only draws the thin gold outline
- [x] Clicking a card opens an in-panel wallpaper detail modal: large original preview (shared `FetchHero` cache with the home carousel, thumbnail fallback while the original downloads), title, `#id · W × H`, a status line, and two buttons — 「设为壁纸」 (applies the cached original or downloads it first) and 「下载 4K 原图」 (downloads the original to `下载\Xianer壁纸\`, then turns into 「打开文件夹」)
- [x] The modal closes via its × button, Esc, or a click on the dimmed backdrop; switching views / paging / searching closes it; grid, sort, paging and search-clear hit targets are disabled while it is open
- [x] Home carousel bottom gradient scrim removed (wallpaper runs edge to edge behind the small `#id-xianer.vip` caption)

## M12 — No sort bar; 4K download goes through the website's quota link

- [x] 热门 / 最新 / 收藏 sort pills removed from 在线壁纸; the grid moves up under the top bar (grid top 84, search summary row moves to y 54..78)
- [x] 「下载 4K 原图」 no longer downloads/copies the attachment directly: `wall-api.php` now returns per item `dl4k` — the site's own signed `?xianer_vip=ID&k=...` link (empty when no 4K link is configured) — plus a top-level `quota { left, limit, msg, vip }`. The bearer token (device login) is sent with page requests so the quota matches the logged-in website account (IP otherwise)
- [x] Clicking 下载 4K 原图 opens that link in the default browser: the site checks and consumes today's quota, records stats and 302s to the real 4K URL; the modal shows 今日 4K 原图剩余 N 次 (decremented locally after opening) and blocks with the site's quota message when 0; a wallpaper without a 4K link shows 这张壁纸没有配置 4K 原图下载链接
- [x] Local `SaveOriginal` worker job / Downloads folder copy removed

## M13 — Renamed to Xianer + X app icon

- [x] The app is called **Xianer**: `CMakeLists.txt` emits `Xianer.exe`, the tray tip / host window title / exit menu / startup log / beautify footer say Xianer, and the packaging, benchmark and CI scripts plus workflow artifacts/releases use `Xianer.exe` / `Xianer-<version>-win64.zip`
- [x] New app icon made of a gold **X** (two rounded diagonal bars, gold gradient with soft glow on a dark rounded square) in `res/app.png` (1024²) and `res/app.ico` (256/128/64/48/32/24/16), compiled in as resource `101` and used for the host window, the panel window and the desktop shortcut
- [x] Desktop shortcut renamed to `Xianer.lnk` (same `--panel` launch); internal ids deliberately stay as they are (CMake target `XianerShell`, data dir `%LOCALAPPDATA%\XianerShell`, window class `XianerShell.*`, mutex / credential target / autostart value names) so existing settings, caches and logins keep working

## M14 — 本地壁纸改成导入式壁纸库 + 壁纸轮播

- [x] 本地壁纸不再直接引用原图片：面板「本地壁纸」的「导入壁纸」与托盘菜单「导入本地壁纸…」都打开多选文件对话框（`PickImageFiles`），`App::ImportLocalWallpapers` 把选中的图片复制进 `%LOCALAPPDATA%\XianerShell\wallpapers\local`（同名同大小复用已有副本，同名不同图加 ` (2)`，上限 200 张，记录在 `wallpaper.local`）；之前没设过壁纸时自动把第一张设为壁纸
- [x] 本地壁纸视图重做成壁纸库：4 列 16:10 封面网格（缩略图在后台线程解码 ≤512 px，`FetchLocalThumb` + 按路径 LRU 96），点卡片设为壁纸并打上「当前」金色描边与角标，悬停卡片右上角出现 ×（移除非当前壁纸会删掉副本；移除当前壁纸会先切到列表下一张，切换完成后再删旧副本）；顶行是「导入壁纸 / 浏览在线壁纸 → / 填充方式」，空状态与底部状态行都有说明，超过一页时提供上一页/下一页
- [x] 壁纸轮播：第二行的开关 + 5 分钟 / 15 分钟 / 30 分钟 / 1 小时间隔（存 `wallpaper.rotate` / `wallpaper.rotate_minutes`），由宿主窗口定时器（`App::UpdateRotateTimer` / `RotateLocalWallpaper`）驱动，至少 2 张才启用；每到一个间隔切到列表里的下一张（跳过已不存在的文件，绕回开头），面板没打开时也照常轮播
- [x] 设置读写补齐 `wallpaper.local`（字符串数组，上限 200）、`wallpaper.rotate`、`wallpaper.rotate_minutes`（1..1440，越界/类型不对回退默认 30），`settings_tests` 覆盖往返、清洗与上限

## M15 — 在线壁纸「导入到本地」（普通用户每天 3 次 / 会员每天 30 次）

- [x] 本地壁纸顶行的「浏览在线壁纸 →」按钮去掉（导入只走「导入壁纸」与在线详情里的「导入到本地」）
- [x] 在线壁纸详情弹层加「导入到本地」按钮：客户端 `ImportDetail` → 工作线程 `ImportJob` 先 `POST /wp-json/xianer/v1/wallpapers/import { id }` 由网站扣一次当日导入次数并取原图地址，再把原图下载进缓存、复制到 `%LOCALAPPDATA%\XianerShell\wallpapers\local`（文件名用壁纸标题）并加进 `wallpaper.local`，随后在本地壁纸列表里可设为壁纸 / 参与轮播；成功/失败与额度提示显示在弹层信息行
- [x] 服务端新增 `inc/wall-import.php`：独立的导入计数表 `wp_xianer_import_quota`（身份口径与下载额度一致：登录按用户、未登录按 IP 加盐哈希），上限沿用「设置 → 常规」的每天免费 / 会员下载次数（默认 3 / 30，可用 `xianer_import_quota_limit` 过滤器单独调整）；列表接口 `quota` 增加 `import_left / import_limit / import_msg`，额度用完时接口返回 `ok=false` 与提示文案、不扣次数
- [x] 弹层信息行同时显示 `4K 剩余 N 次 · 导入剩余 N 次`，导入成功变绿显示「已导入到本地壁纸库」；额度为 0 时客户端直接提示不再请求；旧服务端没有 `import_left` 时自动退化为直接下载原图（不拦、不计次）

## M16 — 桌面美化改为切换卡片 + 拖动到 Dock 固定

- [x] 桌面美化右列整体去掉（固定项列表、移除按钮、「+ 添加应用…」、壁纸设置都不再放在这里）；左列改为四张切换卡片：Dock / 灵动岛 / 桌面组件 / 系统设置，点击卡片在右列显示对应的设置（Dock：托盘区镜像 + 透明度 + 位置；灵动岛：透明度 + 位置；桌面组件：暂无设置占位；系统设置：开机自启）
- [x] 三个显示开关保留在对应卡片右侧：Dock 卡片右侧「显示 Dock」「隐藏任务栏」，灵动岛卡片右侧「显示灵动岛」（小胶囊内联开关，热区优先于整张卡片，点开关不会切卡片）
- [x] 固定项改为拖到 Dock 上固定：`DockWindow` 接受文件拖放（`DragAcceptFiles` + `WM_DROPFILES`），松手后回调 `App::AddPinnedPaths`；纯逻辑抽到 `AppendPinnedPaths`（只收真实存在的文件、按目标路径不区分大小写去重、上限 64，显示名由 `DockDisplayNameFromTarget` 推出），写入 `dock.items` 并刷新 Dock/面板 + 托盘提示；移除固定项仍走 Dock 右键「从 Dock 移除」；`settings_tests` 覆盖去重/目录与不存在路径忽略/上限截断
- [x] 修复面板被测试脚本临时置顶后未还原导致的「界面固定在最前」：测试后恢复非置顶，线上代码路径不再调用 `SetWindowPos(HWND_TOPMOST)`（面板所有定位仍用 `HWND_TOP`）

## M17 — 桌面美化 6 卡片布局 + 任务栏透明化/隐藏方式 + 桌面图标隐藏方式

- [x] 桌面美化左侧栏收窄（252 逻辑 px，账号条横跨整行）、单张切换卡片加高（随窗口高度伸缩，48..76 逻辑 px），切换卡片扩为 6 张：Dock / 灵动岛 / 任务栏 / 桌面图标 / 桌面组件 / 系统设置；内联开关跟随卡片：Dock 右「显示 Dock」、灵动岛右「显示灵动岛」、任务栏右「隐藏任务栏」、桌面图标右「隐藏图标」（开 = 完全隐藏 / 关 = 显示）
- [x] 任务栏卡片右侧设置：新增「任务栏透明化」开关（`TaskbarHide::SetTransparent` 优先 `SetWindowCompositionAttribute` 的 `ACCENT_ENABLE_BLURBEHIND`，失败退回 `WS_EX_LAYERED` 分层半透明）与「隐藏方式」分段（自动隐藏 / 完全隐藏）：自动隐藏走 `ABM_SETSTATE(ABS_AUTOHIDE)`（恢复 `ABS_ALWAYSONTOP`），完全隐藏走原有 `SW_HIDE/SW_SHOW`；设置落在 `settings.json` 的 `taskbar.transparent` / `taskbar.hide_mode`
- [x] 桌面图标卡片右侧设置：隐藏方式分段「显示 / 双击隐藏 / 完全隐藏」（`settings.json` 的 `desktop_icons`）；新增 `services/desktop_icons`：隐藏方式为 `SW_HIDE` 桌面 `SysListView32`，双击隐藏用 `WH_MOUSE_LL` 检测桌面空白处双击（跨进程 `LVM_HITTEST` 判断未点在图标上）切换显隐；explorer 重启 / 分辨率变化后重新应用，启动时恢复上次异常退出遗留的隐藏，退出时还原
- [x] `settings_tests` 覆盖新字段默认值 / 往返 / 名称映射；本地实测：6 卡片切换与内联开关、任务栏透明化开关（合成接口调用 1/1）、自动隐藏把任务栏滑出屏幕并可恢复、完全隐藏 `IsWindowVisible=false` 并可恢复、桌面图标完全隐藏 / 双击隐藏切换与恢复（测试后设置已还原）

## M18 — 透明度滑杆 0..100 + 桌面图标隐藏方式精简

- [x] Dock / 灵动岛透明度由三档分段改为滑杆 0..100：可点击轨道或按住拖动实时预览（`ActOpacitySlider` + 面板 `WM_LBUTTONDOWN`/`WM_MOUSEMOVE`/`WM_LBUTTONUP` 拖拽与 `SetCapture`），右侧百分比数值框显示当前值；`SurfaceSettings::opacity` 改为整数 0..100，`settings.json` 写数字，旧值 `opaque/semi/clear` 读取时换算为 100/50/0；`SurfaceOpacityFactor(percent)` 连续换算（0 时不画背景）
- [x] 桌面图标「隐藏方式」去掉「显示」档，只保留「双击隐藏 / 完全隐藏」；卡片右侧「隐藏图标」开关关闭 = 显示、开启 = 按所选隐藏方式生效（开启默认完全隐藏），内联开关与分段状态同步
- [x] 本地实测：滑杆拖动/点击数值与 `settings.json` 一致（65/30/40/100）；桌面图标分段与开关切换后 `desktop_icons` 与桌面列表显隐一致；`settings_tests` 通过；测试后设置已还原

## M19 — 移除任务栏透明化

- [x] 实测 Windows 11 26H2（build 26300）系统任务栏由 XAML 渲染，外部进程的常规透明手段全部无效：`SetWindowCompositionAttribute`（blur/acrylic/hostbackdrop，作用于 `Shell_TrayWnd` 与 `Windows.UI.Composition.DesktopWindowContentBridge` 均返回成功但像素零变化）、桥接子窗口 `WS_EX_LAYERED` 分层透明、`DwmSetWindowAttribute(DWMWA_SYSTEMBACKDROP_TYPE)`、DWM 背景属性均不改变任务栏背景（系统「透明效果」开关只把纯色 28 切到近乎不透明的 33..37）；真透明只能注入 explorer.exe 改 XAML 画刷，按用户决定不做该注入
- [x] 移除「任务栏透明化」功能：删除面板任务栏卡片右侧的透明化开关与 `ActToggleTaskbarTransparent`、`App::SetTaskbarTransparent`、`TaskbarHide::SetTransparent/transparent()/ApplyTransparency` 及 `SetWindowCompositionAttribute` 相关代码；删除 `Settings::taskbarTransparent` 与 `taskbar.transparent` 写入（旧 `settings.json` 中的 `transparent` 读取时忽略）；任务栏卡片右侧只保留隐藏方式分段（自动隐藏 / 完全隐藏）
- [x] `settings_tests` 移除透明化断言，新增「不再写出 `transparent` 且旧文件带 `transparent` 可正常读取」用例；本地实测面板任务栏卡片布局与隐藏方式切换正常

## M20 — Dock 图标去底块、点击修复、固定项切换已有窗口、隐藏任务栏保留托盘/镜像与开始菜单

- [x] Dock 图标去掉背景：`RenderItemTile` 不再画半透明圆角底块与描边，只保留图标本身（`kIconFill` 0.78）
- [x] 隐藏任务栏后镜像/托盘消失：实测 Win11 26H2 用 `ShowWindow(SW_HIDE)` 会让任务栏 UIA 树整体不可读（`ControlFromHandle` 0 个节点，托盘与任务栏项都扫不到）；`TaskbarHide` 的完全隐藏改为分层透明——给 `Shell_TrayWnd` 加 `WS_EX_LAYERED | WS_EX_TRANSPARENT` 并把 alpha 设为 0，视觉完全消失且鼠标穿透，但窗口保持「可见」、XAML/UIA 树完整（实测隐藏后仍能扫到 5 个任务栏按钮 + 5 个托盘项）；恢复与启动时 `RecoverIfNeeded` 都还原原扩展样式与 alpha，退出/关闭开关/Dock 隐藏时恢复
- [x] 点击任务栏镜像项无反应：Win11 下 `LegacyIAccessible::DoDefaultAction` / `Invoke` 返回成功但不会切换窗口；改为 `ActivateOnThread` 按 AUMID → 打包应用家族 → explorer.exe → 缓存元素窗口句柄 → 标题依次找到真实顶层窗口，再按任务栏语义切换（后台置前 / 前台最小化 / 最小化还原），仅固定未运行的应用才走 `shell:AppsFolder\<AUMID>` 启动；新增 `services/window_focus`（`FindTopLevelWindowForExe` / `FindTopLevelWindowByTitle` / `SwitchToTopLevelWindow` / `ActivateTopLevelWindow`）
- [x] 前台锁处理：切换前先用任务栏开始按钮的 UIA Toggle 状态关闭已打开的开始菜单；前台是快速设置（`ControlCenterWindow`）/ 任务视图等系统弹层时先按 Esc 关掉；`BringToForeground` 附加前台与目标线程输入队列，失败后短暂重试并模拟一次 Alt 松开解锁；`IsEffectivelyForeground` 兼容系统把前台留给 DWM cloaked 幽灵窗口（搜索/开始宿主）的情况
- [x] 点击左侧固定图标总是新开实例：`DockWindow` 新增 `SetPinnedActivateHandler`，`App::ActivateOrLaunchPinned` 由 `LaunchExePath`（解析 .lnk）得到 exe 后用 `FindTopLevelWindowForExe` 找已运行窗口，找到就转给镜像线程激活（切换/最小化/还原，与任务栏一致），找不到才 `ShellExecuteW` 启动；Win11 记事本这类商店包进程按 exe 文件名不区分大小写匹配
- [x] 开始菜单：「开始」磁贴改调 `TaskbarMirror::OpenStartMenu`，通过 UIA 找到任务栏 `StartButton` 并 `IUIAutomationTogglePattern::Toggle()` 开关系统开始菜单（不可用时退回模拟 Win 键）；实测截屏确认开始菜单能打开/关闭，任务栏隐藏时同样有效
- [x] 本地实测（Win11 26H2 build 26300，隐藏任务栏 + Dock 透明度 0）：隐藏后日志 `Mirror: UIA snapshot 6 items`、`Mirror: tray 5 items`，托盘网络图标点击弹出快速设置；快速设置打开时点 Dock 上 Edge → 关掉弹层并切到 Edge；固定资源管理器/记事本在已有窗口时切换、前台点击最小化、最小化后还原均不再新开实例；开始磁贴开/关系统开始菜单；`XianerSettingsTests` 通过

## M21 — 九宫格启动台、悬停延迟窗口预览、托盘合并上拉框

- [x] Dock 最左按钮改为矢量 3×3 九宫格（蓝色圆角点，悬停加亮），点击打开/关闭应用启动台（`App::ToggleLaunchpad`），不再走系统开始菜单
- [x] 悬停图标延迟 450 ms 弹出窗口预览（`DockWindow` 的 `kPreviewTimerId` + `dock_preview.{h,cpp}` 独立弹窗 `XianerShell.Preview`）：每窗口一张卡片（标题单行省略），多窗口并排多张卡片（最多 4 列）；缩略图用 `DwmRegisterThumbnail` + `DWM_TNP_SOURCECLIENTAREAONLY=FALSE` 实时显示真实窗口内容（最小化窗口也显示最后画面）；点击卡片按 `hwnd:<hex>` 走镜像激活切到对应窗口（`Mirror: activate 'hwnd:...'`）；鼠标离开卡片与图标区域约 80 ms 内自动收起，Esc/切焦点/DPI 变化也会收起
- [x] 多窗口发现 `window_focus::FindPreviewWindows`：`hwnd:` 直接命中；否则按 AUMID（`SHGetPropertyStoreForWindow` + `PKEY_AppUserModel_ID`）找同应用种子窗口并把同 exe 文件名的窗口并入（排除共享宿主 `applicationframehost.exe`/`runtimebroker.exe`）；覆盖商店应用路径匹配、Explorer、图标来源 `.exe` 与名字兜底；没有窗口的应用（如未运行的固定项）不弹预览
- [x] 右侧系统托盘不再平铺：整个托盘收进 Dock 右侧一个向上尖角按钮（`trayToggle`，展开时高亮），点击在按钮上方弹出「上拉框」面板 `TrayPanelWindow`（`XianerShell.TrayPanel`，GDI 双缓冲绘制 + DWM 圆角，行高 44 逻辑 px）：行内容 = 应用图标 / Segoe Fluent Icons 字形 / 名字首字 + 名称；左键执行对应真实托盘按钮（`Mirror::ActivateTray`），右键先收起再弹真实托盘菜单（`Mirror::TrayContextMenu`，右键前临时去掉任务栏 `WS_EX_TRANSPARENT` 避免菜单被穿透）；打开时面板激活自己，失去激活（点面板外任意处 / 前台切走）、Esc、再点尖角按钮、托盘项变空或消失都会收起并把焦点还给原窗口；面板开着时不弹窗口预览
- [x] `XianerShell.Preview` / `XianerShell.TrayPanel` 加入窗口枚举跳过表（镜像与窗口焦点）；`CMakeLists.txt` 加入 `dock_preview.cpp` / `tray_panel.cpp`；`XianerSettingsTests` 通过；本地实测：九宫格开/关启动台、悬停 0.3 s 不出 / 0.55 s 出预览、资源管理器 3 个最小化窗口 3 张卡片且缩略图正常显示、点第 2 张卡片切到对应窗口并收起、移开光标自动收起、上拉框 5 行显示与点击/收起

## M22 — 开始菜单按钮、控制中心（内嵌 Wi-Fi/蓝牙/音量/亮度控件 + 隐藏托盘图标网格）

- [x] Dock 九宫格右侧新增「开始菜单」按钮（矢量 Windows 四格蓝色 logo，`Item::startMenu` + `DockWindow::SetStartMenuHandler`）：点击经 `TaskbarMirror::OpenStartMenu` 用 UIA `TogglePattern` 切换系统开始菜单（任务栏分层隐藏时同样有效），九宫格仍打开自研启动台；两按钮都不参与悬停预览与右键菜单
- [x] 上拉框重写为控制中心（`shell/tray_panel`，320 逻辑 px 宽，GDI 双缓冲 + DWM 圆角）：顶部 Wi-Fi / 蓝牙两个开关磁贴（开启蓝色、关闭灰色、无硬件禁用色），下方声音滑杆（Core Audio，含静音按钮与百分比；可点击跳值/拖动，`SetCapture`）与显示器亮度滑杆（DDC/CI VCP 0x10），再往下是「隐藏的图标」6 列网格（最多 10 个图标）与剩余托盘行（表情、输入法、应用托盘图标）；系统托盘里的「显示隐藏的图标 / 网络 / 音量」旧行不再重复列出（`IsControlCenterReplacedTrayButton`）
- [x] 新建 `services/quick_controls`：独立工作线程顺序处理命令（MTA + WinRT apartment），UI 线程只读快照 `QuickState`（`Snapshot`），变化后 `PostMessage(kMsgQuickState)` 通知刷新；Wi-Fi 走 `WlanEnumInterfaces` / `WlanQueryInterface`（radio_state + current_connection 读 SSID）/ `WlanSetInterface(radio_state)`（本机无 WLAN 接口显示「不可用」）；蓝牙走 WinRT `Radio::GetRadiosAsync` / `SetStateAsync`（日志 `Quick: bluetooth on/off -> ok`）；音量/静音走 `IMMDeviceEnumerator` → `IAudioEndpointVolume`；亮度走 `GetPhysicalMonitorsFromHMONITOR` → `GetVCPFeatureAndVCPFeatureReply` / `SetVCPFeature`
- [x] 隐藏托盘图标：镜像线程在启动后首次扫描时打开系统溢出浮层（`TopLevelWindowForOverflowXamlIsland`）截屏，按 UIA 子项 `NotifyItemIcon` 的屏幕矩形裁出每个图标位图（`MirrorSnapshot::hidden`，`MirrorHiddenIconsEqual` 仅按数量/名字/尺寸比较避免重复发布），再按「显示隐藏的图标」按钮关闭浮层并把焦点还给抓取前的窗口；控制中心面板用色键把浮层底色转成预乘 alpha 位图 `AlphaBlend` 绘制（深色面板里不出现浅色方块）；点击网格图标先收起面板再走 `TaskbarMirror::ActivateHiddenTray`（打开浮层 → 按名字（回退下标）触发对应按钮 → 关闭浮层）；抓取只在启动时与面板收起后在后台按需刷新（指纹只含应用托盘图标、60 秒节流），面板打开时不抓，避免溢出浮层抢前台把面板自动收起
- [x] 点击 Wi-Fi / 蓝牙 / 静音磁贴与拖动滑杆通过 `SetToggleHandler` / `SetSliderHandler` / `SetHiddenIconHandler` 接到 `App`：`QuickControls::SetWifiEnabled / SetBluetoothEnabled / SetMuted / SetVolume / SetBrightness` 与 `TaskbarMirror::ActivateHiddenTray`；面板打开时先 `QuickControls::RequestRefresh()` 取最新状态
- [x] `CMakeLists.txt`：`XIANER_CORE_SOURCES` 加入 `quick_controls.cpp`，XianerShell 链接 `dxva2` / `wlanapi` / `msimg32`，并从 Windows SDK 自动拼出 cppwinrt 头目录（`Windows Kits/10/Include/<SDK>/cppwinrt`）；`.github/workflows` 的 CI 构建沿用同一 CMake 配置
- [x] `settings_tests` 新增 `TestHiddenIconsEqual`（名字/尺寸/顺序/数量变化，像素变化不触发重新发布）并通过；本地实测：启动后 `HiddenTray: captured 10 icon(s) from 351x171 flyout`、面板打开 `TrayPanel: show 1 row(s), 10 hidden icon(s)` 并保持可见、蓝牙开关 `Quick: bluetooth off -> ok` / `on -> ok` 且面板不收起、音量滑杆 100→57→100、亮度滑杆实际改变显示器亮度（DDC 读回 60）并恢复 100、点隐藏图标 `HiddenTray: activate 'WorkBuddy' [1] (name) -> ok` 切到对应窗口（无名图标按下标激活「蓝海加速」）、点面板外/Esc 收起并把焦点还给原窗口、开始菜单按钮打开系统开始菜单、九宫格开关启动台、悬停延迟预览与多卡片点击切换仍正常

## M23 — Dock 矢量按钮尺寸统一、控制中心纯图标网格、预览卡片单行标题

- [x] Dock 九宫格（启动台）与四宫格（开始菜单）矢量图形改为占满与其他应用图标相同的 `kIconFill`（0.78×磁贴）内接区域：九宫格 `unit = span / 3.6`，四宫格 `unit = span / 2.16`，与图标列视觉等高
- [x] 控制中心底部不再显示任何文字：「隐藏的图标」标题删除，隐藏的托盘图标与剩余托盘按钮（表情、输入法…）合并进同一组 6 列纯图标网格（每格 40 逻辑 px、悬停高亮、右键仍弹真实托盘菜单）；托盘按钮改为在格内居中绘制 24px 应用图标或 21px 字号字形，无名字文本，面板高度随之缩小
- [x] 预览面板去掉顶部应用名/窗口数标题栏：每张卡片底部只保留一行「窗口小图标（`WM_GETICON` → 窗口类 → 进程 exe 图标，16 逻辑 px）+ 省略号窗口标题」，`kHeaderH` 移除、面板相应变矮
- [x] 本地实测：Dock 九宫格/四宫格与文件夹等图标等高；控制中心 `TrayPanel: show 2 row(s), 10 hidden icon(s) at 2160,1479 480x456`，截图确认两排纯图标（6 + 6：10 个隐藏图标 + 表情/输入法），点输入法格 `TrayPanel: activate '任务栏输入指示 中文模式'` 成功；预览 `Preview: show '文件资源管理器' 3 window(s) at 1131,1680 960x255`，截图确认每卡底部仅图标+标题；`XianerSettingsTests` 全部通过

## M24 — 预览无外边框、移除多余竖线、启动台上拉定位且只列桌面图标

- [x] 预览面板 `shell/dock_preview`：去掉整个面板的 1px 外框（`FrameRect`），只保留深色底与 DWM 圆角
- [x] 去掉 Dock 右端「显示桌面」窄条（之前被缩放成 chevron 下方一条突兀短竖线）；`DockWindow::RebuildModel` 不再生成 `peek` 项，其余 `showDesktop` 代码路径保留但不再使用
- [x] 启动台改为「上拉」定位：`LaunchpadWindow::PlaceWindow/PlacementRect` 以 Dock 条带矩形为上拉锚点（`DockWindow::barScreenRect()` 给出不含顶部悬停余量的条带屏幕矩形），底边在 Dock 上沿上方 10 逻辑 px、水平居中、夹在工作区内；DPI/显示变化时同样按锚点重排；无 Dock 锚点时贴工作区底边居中
- [x] 启动台只显示桌面图标：`services/app_index` 新增 `ScanDesktopApps`（`paths::DesktopDirs()` = 用户桌面 + 公共桌面，不递归子目录，`.lnk`/`.url`，沿用不想显示过滤与同名去重；`XIANER_DESKTOP_DIR` 可覆盖用于测试），`LaunchpadWindow::EnsureApps` 改用它（2 秒缓存，每次打开都会刷新，并清理开始菜单遗留的旧图标缓存）；空状态文案改为「桌面上没有找到应用快捷方式」
- [x] `settings_tests` 新增 `ScanDesktopApps` 用例（只扫顶层、含 `.url`、过滤卸载类、环境变量覆盖）并通过；本地实测：`Launchpad: scanned 32 desktop shortcut(s)`，截图确认网格为桌面图标（Chrome/ChatGPT/LANDrop/Edge/NVIDIA/Photoshop 等），窗口矩形 `(990,735)-(2850,1935)` 贴在 Dock 条带上沿（1896+54-15=1935）；预览截图确认无外框、底部仅图标+标题；Dock 截图确认不再有短竖线

## M25 — 启动台图标去掉底块背景

- [x] `LaunchpadWindow::RenderPage` 不再给每个应用图标垫圆角底块（原 `White(0.07/0.13)` 的 96 逻辑 px 方块），只保留图标本身；悬停时仍以低透明度高亮整格
- [x] 本地实测截图确认启动台网格里图标直接贴在面板背景上，无方块底；`Xianer.exe` 1,176,064 B，`dist/Xianer-0.1.0-win64.zip` 570,764 B

## M26 — 隐藏任务栏 Dock 下移、控制中心托盘按钮独立一排、启动台点外关闭、预览去外框 + 悬停全屏预览

- [x] 隐藏任务栏后 Dock 自动下移：`DockWindow::SetTaskbarHidden(bool)`（由 `App::UpdateTaskbarHide` 调用）——系统任务栏分层透明后仍占着工作区并被 appbar 管理器的 `ABM_QUERYPOS`/`ABM_SETPOS` 避让（实测 SETPOS 请求底边 2160 被夹回 2088），因此保留系统给的预留条带（工作区仍到 1998），但 `Layout()` 在 `taskbarHidden_` 时以显示器底边定位 Dock 窗口（AppBar 与非 AppBar 两路都改），窗口从 `(1345,1896)-(2494,2076)` 下移到 `(1345,1968)-(2494,2148)`；取消隐藏任务栏后自动回位
- [x] 控制中心托盘按钮单独一排：`TrayPanelWindow::ApplyLayout` 把剩余托盘按钮（表情、输入法…）排在自己的 6 列一行，隐藏托盘图标另起一组排在下面，两组之间留 16 逻辑 px 并画一条 1px 分隔线（`dividerY_`）；`Paint` 对应绘制，高度随两组行数计算
- [x] 启动台点击外部关闭：`LaunchpadWindow` 打开时记录 `openedFg_` 并激活自己，`WM_ACTIVATE(WA_INACTIVE)` 立即 `Hide()`；`SetForegroundWindow` 失败时由 `kTimerFocus`（120 ms `PollForeground`）在前台变化或在启动台矩形外按下鼠标时关闭；Esc/× 关闭时把焦点还给 `openedFg_`，点击外部抢走焦点时不还
- [x] 预览面板去掉卡片外层悬停框（`dock_preview` 不再画 `RoundRect` 底色 + 描边），只保留缩略图细边框与底部图标+标题一行；新增右键收起
- [x] 悬停预览卡片全屏预览（peek）：`XianerShell.Peek` 覆盖窗（普通弹出窗，非 layered）铺满锚点显示器、黑底，`DwmRegisterThumbnail` 把该窗口按原始宽高比最大化居中实时显示；`WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`，`WM_NCHITTEST` 返回 `HTTRANSPARENT`、点击即收起；以「插入到预览面板下方」的方式显示保持卡片面板可用；悬停/点击区间用光标位置轮询判定（`UpdateHoverAtCursor`），避免覆盖窗改变 z 序导致的虚假 `WM_MOUSELEAVE`；`SetPeekHandler` → `DockWindow::SetPeekActive` 让 Dock 忽略本程序覆盖窗触发的 `ABN_FULLSCREENAPP` 广播（否则 Dock 自我隐藏并连带收起预览）；`Hide`/`ClearCards` 一律 `StopPeek`
- [x] 本地实测（Win11 26H2，3840×2160@150%，hide_taskbar=full）：Dock 矩形 `(1345,1968)-(2494,2148)` 贴屏幕底边、截图确认；控制中心 `TrayPanel: show 2 row(s), 11 hidden icon(s)` 截图确认表情/「中」独占第一排、分隔线、隐藏图标网格；点第二格 `TrayPanel: activate '任务栏输入指示 …'` 命中；启动台点击外部 0.4 s 内 `Launchpad: hidden`（前台切回桌面 Progman）；悬停资源管理器图标出 3 卡预览，移到卡片上日志 `Preview: peek hwnd ... -> 3840x632 at 0,764` 且 Dock 不再因 `ABN_FULLSCREENAPP` 隐藏；`XianerSettingsTests` 全部通过

## M27 — 启动台/控制中心去边框 + 半透明背景、预览与全屏预览按窗口真实宽高比等比（修复变形）

- [x] 启动台：`RenderChrome` 去掉面板 1px 外框（`StrokeRound White(0.10)`），底色 alpha 0.985 → 0.80，透过 D2D 半透明圆角底色看到后面的壁纸/窗口（DirectComposition，透明像素直接合成）
- [x] 控制中心（上拉框）：`TrayPanelWindow` 窗口加 `WS_EX_LAYERED` + `SetLayeredWindowAttributes(kPanelAlpha=220, LWA_ALPHA)`，`Paint` 去掉 `FrameRect` 外框线；实测 DWM 圆角在 layered 窗口上仍然生效、面板半透明可见底下的壁纸/窗口
- [x] 预览变形修复：最小化窗口的 `GetWindowRect` 返回 -32000 附近的图标占位矩形（宽高比完全不对，全屏预览被拉成 3840×632）；新增 `WindowBoundsRect()`：`GetWindowPlacement` 的 `showCmd` 为最小化时改用 `rcNormalPosition`，否则用 `GetWindowRect`；新增 `FitAspect()` 等比居中适配（卡片缩略图适配 184×104 槽位并加暗色留边底色 `RGB(16,18,24)`，新增 `Card::thumbDest` 作为 `rcDestination`；全屏预览 peek 用同一函数适配整个显示器）
- [x] 说明：系统开始菜单由 explorer/StartMenuExperienceHost 自己绘制（边框、亚克力背景），按项目约束不注入 explorer，不能从外部去掉其边框/改背景；本次只改了本程序自绘的启动台与控制中心
- [x] 本地实测：启动台截图 `m29_launchpad.png`（无边框、半透明）；控制中心 `m29_panel.png`（无边框、半透明、圆角保留）；最小化 Edge 悬停卡片 → `Preview: peek hwnd ... -> 1499x2160 at 1170,0`（按还原尺寸等比、不再拉扁）；`XianerSettingsTests` 全部通过

## M28 — 启动台图标锯齿/毛边修复（按缩放提取 + 预乘 alpha）

- [x] 原因一（分辨率不匹配）：启动台图标固定按 72 px 位图提取，但 150% DPI 下 64 逻辑 px 实际占 96 物理像素，图集 1:1 放进 72→96 被双线性放大 1.33×，圆角/斜线边缘出现台阶状锯齿与发虚
- [x] 原因二（alpha 未预乘）：`IShellItemImageFactory::GetImage` 返回直通 alpha（RGB 原色 + alpha 渐变），图集纹理按 `D2D1_ALPHA_MODE_PREMULTIPLIED` 创建却直接拷贝原像素，半透明边缘被当作预乘值绘制 → 发亮/彩色镶边（VSCode 边缘的青色边）
- [x] 修复：`ExtractShellIcon` 输出前统一预乘（`(c*a+127)/255`），Dock 与启动台共用，一并受益；`kAssetCacheVersion` 1→2 作废旧缓存的直通 alpha 数据（`settings_tests` 版本位测试同步改为 `kAssetCacheVersion+1`）
- [x] 修复：启动台图标尺寸动态化——`LaunchpadWindow::iconPx_ = clamp(round(64 × scale), 32, 256)`（150% 下 96 px），`IconJob/IconReady` 携带 `sizePx`，图标线程按任务尺寸用对应的 `AssetDiskCache`（移除成员 `diskCache_`，Prune 用 `pruneSizePx_`），`OnIconReady` 用 `AssetIconKey(path, sizePx)` 且丢弃尺寸已过期的结果；`UpdateIconPixels()` 在缩放变化时清空精灵并释放图集
- [x] 本地实测（3840×2160@150%）：`Launchpad: icon worker (0 memory hit(s), 0 disk hit(s), 32 extracted)`，`cache/icons/96` 生成 32 个 96×96、版本 2、半透明边缘全部满足 `c ≤ a` 的缓存；放大截图 `m31_zoom_vscode.png` / `m31_zoom_chrome.png` 边缘平滑无锯齿无彩边；Dock 截图 `m31_dock.png` 正常；`XianerSettingsTests` 全部通过

## M29 — Dock 背景层级修复、Dock 浮动显示（不占工作区）、悬停预览原位原尺寸且无背景

- [x] Dock 背景不再盖住图标：`DockWindow::Layout()` 重建背景后直接 `RenderBackground()`，不再把背景 `RemoveVisual/AddVisual` 置顶；每个新建的 `it.surface` 创建后立即 `root()->RemoveVisual(v); root()->AddVisual(v, FALSE, nullptr);` 移回最上层（`CreateSurface` 的 `insertAbove=TRUE` 会插到最底层）
- [x] 设置面板 Dock 页新增「浮动显示」开关（`Settings::dockFloating` / `settings.json` 的 `dock.floating`，动作 `ActToggleDockFloating`，带说明文字「浮动显示：Dock 浮在窗口上方、不占用屏幕空间，最大化的窗口可以延伸到屏幕底部。」）；`App::SetDockFloating` 改设置 → `DockWindow::SetFloating` → `UpdateTaskbarHide`
- [x] `DockWindow::SetFloating(bool)`：`floating_=true` 时 `UnregisterAppBar()` 不占工作区，`Layout()` 按显示器物理 bounds 水平居中、贴显示器底边；`RegisterAppBar`/`UpdateAppBarPos`/`Show`/`OnTaskbarCreated` 在浮动时跳过 AppBar；关闭时恢复注册
- [x] 隐藏任务栏 + 浮动时工作区延伸到屏幕底：`TaskbarHide::SetFullWorkArea(bool)` 用 `SystemParametersInfo(SPI_SETWORKAREA, …, SPIF_UPDATEINIFILE)` 把主显示器工作区底边设为 `rcMonitor.bottom`（记下原底边，关闭或 `RestoreAll` 时仅在未被他人改动时恢复）；`App::UpdateTaskbarHide` 末尾调用
- [x] 悬停预览的放大预览改为原位原尺寸：`DockPreviewWindow::StartPeek` 取窗口屏幕矩形（最小化用 `GetWindowPlacement` 的 `rcNormalPosition`），裁剪到显示器内；覆盖窗 `SetWindowPos` 只占该矩形（`b.left+dest.left, b.top+dest.top, dw, dh`），`rcDestination={0,0,dw,dh}` 缩略图铺满覆盖窗，去掉整屏黑底；窗口完全在另一显示器时才回退等比适配当前显示器
- [x] 修复「点开始菜单要点两次才弹出」：开始菜单关闭时对任务栏 `StartButton` 调 UIA `TogglePattern::Toggle()` 虽返回 `S_OK`，但其它应用窗口在前台时系统前台锁会拦下菜单激活（第一次点击无效，第二次才弹）；`TaskbarMirror::Impl::OpenStartMenuOnThread` 改为：仅当 `CurrentToggleState == ToggleState_On` 时用 UIA Toggle 关闭，否则一律 `SendStartMenuKey()`（模拟 Win 键）打开。实测连续 3 次在 WorkBuddy 窗口前台时单击 Dock 开始按钮均一次弹出（日志 `Start: toggle via Win key`，前台切到搜索窗口，界面亮度 229→150）
- [x] 本地实测（3840×2160@150%）：设置面板 Dock 页显示「浮动显示」开关（截图 `m32_panel_now.png`）；关→开日志 `Dock: appbar removed` / `Dock: floating -> on` / `WorkArea: extended to 2160`，工作区 0,0,3840,2160，Dock 矩形 (1396,1968)-(2443,2148)，记事本最大化矩形 -11,-11,3851,2171 到屏幕底；原位预览日志 `Preview: peek hwnd ... -> 1709x962 at 628,595`，Peek 窗口 rect (628,595)-(2337,1557)，截图 `m33_peek_nobg.png` 确认无背景、原尺寸原位；`XianerSettingsTests` 全部通过（含 floating 读写往返用例）

## M30 — 开始菜单上移到 Dock 之上、控制中心不再弹出系统隐藏图标浮层

- [x] 开始菜单盖住 Dock 图标修复：开始菜单默认贴在（隐藏的）任务栏上沿打开（卡片底边 2088），浮动 Dock 占着屏幕底边 1968–2148 → 菜单盖住 Dock 图标。`TaskbarMirror::OpenStartMenu(const RECT* dockBar)` 由 App 传入 `DockWindow::barScreenRect()`；`OpenStartMenuOnThread` 发 Win 键后 `RepositionStartMenuAboveDock` 轮询前台 `Windows.UI.Core.CoreWindow`（SearchHost 的「搜索」窗口），按「监视器底边 − 任务栏高度（窗口底部透明留白）」推默认卡片底边，若与 Dock 条带水平重叠且默认位置会盖住 Dock，则 `SetWindowPos` 把窗口上移，使卡片底边 = Dock 条带上沿 − gap（gap = max(8, 任务栏高/5)）；目标位置幂等，重复打开不会继续上移，与 Dock 不重叠时不动。实测：日志 `Start: moved menu above Dock (window bottom 2160 -> 2080, dock top 2022)`，窗口矩形 (1276,745)-(2563,2080)，卡片底边 2008 在 Dock 条带 2022 之上，截图 `m39_start_moved.png` 确认 Dock 图标不再被盖
- [x] 控制中心右下角弹系统浮层修复：原来控制中心收起后 `TrayPanelWindow` hidden 回调调用 `TaskbarMirror::RequestHiddenIcons()`，超过 60 秒会 `CaptureHiddenIcons` 打开真实系统溢出浮层抓图标再关闭，右下角会闪出系统「显示隐藏的图标」面板。移除 `RequestHiddenIcons` / `kMsgHiddenRefresh` / `hiddenWanted_` / `suppressHiddenRefresh_` 及收起时的刷新调用；隐藏托盘图标只在启动后抓一次（失败时隔 60 秒以上重试），之后不再弹出系统浮层；日志实测旧版收起后 `HiddenTray: captured ...`（18:31:25.528），新版仅在启动时抓一次（18:38:03.908）
- [x] 本地实测：`XianerSettingsTests` 全部通过
## M31 — 修复「开始菜单仍盖住 Dock 图标」：移动真正的开始菜单宿主窗口

- [x] 根因：M30 的 `RepositionStartMenuAboveDock` 轮询前台 `Windows.UI.Core.CoreWindow`，命中的是 SearchHost 的「搜索」窗口（`搜索`，1287×1335），而可见的开始菜单卡片由 StartMenuExperienceHost 的整屏宽 CoreWindow（标题「开始」/“Start”，`(0,0)-(3840,2088)`，卡片底边 = 窗口底边 − 24px）绘制；移动「搜索」窗口对可见菜单完全无效。且该窗口不在 `EnumWindows` 列表里（`GetTopWindow/GetWindow(GW_HWNDNEXT)` 也遍历不到），必须 `FindWindowW(L"Windows.UI.Core.CoreWindow", L"开始")`（兼容 `Start`），用 `IsCloakedWindow()` 判断是否已打开（关闭时 cloaked=2，打开时 0）
- [x] 修正 `RepositionStartMenuAboveDock`：轮询找到开始菜单宿主窗口并等展开动画后，`cardBottom = wr.bottom − inset`（inset = `MulDiv(16, dpi, 96)`，150% 下实测 24px），目标 `cardBottom = dockBar.top − gap`（gap = `max(8, MulDiv(10, dpi, 96))` = 15），`SetWindowPos(SWP_NOSIZE)` 仅上移窗口；幂等：已在上方（`cardBottom ≤ target + 2`）不再移动；`SearchHost` 窗口不再被移动
- [x] 实测（3840×2160@150%，浮动 Dock bar top 2022）：单击 Dock 开始按钮，日志 `Start: moved menu above Dock (card bottom 2064 -> 2007, dock top 2022)`，开始菜单窗口 `(0,-57)-(3840,2031)`，截图 `m47_crop.png` 确认卡片底边 2007、Dock 全部图标完整露出；关闭后重开位置保持且不重复移动（无第二条 moved 日志）；`XianerSettingsTests` 全部通过

## M32 — 灵动岛展开态重做（三栏 + 农历月历 + 媒体封面/进度 + 性能行）、频谱拆为桌面组件、隐藏托盘图标右键真实菜单

- [x] 灵动岛展开态重做为 940×232 逻辑 px 三栏（圆角 16 渐变面板 + 白 0.12 描边 + 中/右竖分隔线 + 底部横分隔线）：左栏日期 + 紫色星期、58 px 大时钟（紫色小时冒号 / 浅白分钟）、今日/本周进度条与百分比（右对齐）、`HH:MM:SS` 与 `周d/7`；中栏 63px 圆角封面（SMTC 缩略图 WIC 解码 → `ID2D1Bitmap1`，无封面时紫蓝渐变 ♪ 占位）、标题/歌手、进度条（白轨道 + 已播白条 + 紫色光晕白点）与 `pos`/`-remaining` 时间（无时长时隐藏）、三个纯白矢量按钮（上一首/播放暂停/下一首）；右栏红色「今天 · 星期X」、54 px 日期数字、农历 + ISO 周（`冬月廿四 · 第53周`）、红色节日胶囊标签、月历（`一月 2027` + ‹ › 翻月 1900–2100、周一起始表头、6 行、今天红圈白字 + 小白点、节日红点/节气灰点）。底部居中一行系统性能：`CPU x% 内存 x% · ↓ recv ↑ send · 磁盘 读 … 写 …`
- [x] 去掉展开态顶部时间药丸（用户反馈），中栏封面/文案/进度条/按钮整体上移约 10–11 逻辑 px；并按「只是参考，做得更好看」做视觉润色（渐变面板、细分隔线、封面占位渐变、进度条光晕、标签描边、今天红圈外发光环、· 分隔）
- [x] 交互：展开态点击先判日历左右箭头（逻辑 (890,36)/(916,36)，半径 14）翻月并写日志 `Island: calendar -> 2027 二月`，再判三个媒体按钮（圆心 x 343/411/479、y 168，半径 26）→ `Island: media button 0/1/2` → SMTC 命令 `Media: command 1/2/3 -> ok`，其余点击收起；`WM_NCHITTEST` 按展开圆角半径 16 裁角
- [x] 新增 `services/lunar`（纯函数，进 `XIANER_CORE_SOURCES`）：`DaysInMonth`、`MondayBasedWeekday`、`IsoWeekNumber`（周四所在年）、`SolarToLunar`（嵌入 1900–2100 农历表，来自 ISC License 的 `solarlunar`）、`LunarMonthName/LunarDayName/LunarDateText`、`SolarFestival/LunarFestival/FestivalName`（含除夕=次日正月初一、公历优先）、`SolarTermName`（24 节气 C 值公式 1900–2099）
- [x] SMTC 扩展：`MediaState` 新增 `durationMs/positionMs/positionStampMs` 与 `MediaArt`（`shared_ptr<const vector<uint8_t>>`）；`QueryState` 读 `GetTimelineProperties`，`FetchArt` 按 `title|artist|app` 缓存封面（`.Thumbnail().OpenReadAsync()`，上限 8 MB，仅键变化时拉取）；日志 `Media: %ls '%ls' - '%ls' (%ls) %llds/%llds art=%zu`
- [x] 频谱拆为桌面组件：新增 `shell/spectrum_widget`（`XianerShell.SpectrumWidget`，320×96 逻辑 px，20 柱，位于灵动岛下方居中、普通层叠不置顶、`WS_EX_TRANSPARENT|WS_EX_NOACTIVATE` 鼠标穿透，WASAPI loopback 仅开启时运行）；设置 `widgets.spectrum`（默认 false）；设置面板「桌面组件」页新增「音频频谱」开关；灵动岛不再启动/绘制频谱（移除 `spectrum_/bands_` 与 `kMsgSpectrum`），展开态保留系统性能实时数据
- [x] 隐藏托盘图标右键真实菜单：`TrayPanelWindow` 隐藏图标格 `WM_RBUTTONUP` → 日志 `TrayPanel: hidden icon context menu '<name>' [i]` → 收起面板 → `TaskbarMirror::ContextMenuHiddenTray` → worker 线程 `ContextMenuHiddenOnThread`（`FindOverflowElement` 打开溢出浮层 → `FindOverflowFlyout` → 按 `NotifyItemIcon` 名字匹配（回退下标）取屏幕矩形 → `SetCursorPos` + `SendInput` 右键 → 日志 `HiddenTray: context menu '<name>' [i] (name) at x,y -> ok (fg ...)`），用户可点真实菜单里的「退出」
- [x] 单测：新增 `TestLunarCalendar`（ISO 周/周一基准星期/农历转换 2024–2027 春节与闰月/节日/节气/边界）与 `IslandFormatFullClock/MonthDay/WeekdayShort/TimeProgressPercent/WeekProgressPercent` 断言；`TestSettingsIslandRoundTrip` 加 `widgets.spectrum` 往返/默认/类型不符断言；`XianerSettingsTests` all passed
- [x] 本地实测（3840×2160@150%，XianerSettingsTests all passed）：展开态 rect `(1215,15) 1410×348` 截图 `m50_island_expanded.png`、媒体态 `m50_island_media.png`（fakemedia 无 timeline/thumbnail，进度条时间与封面解码分支仅编译通过未真机验证）；按钮/翻月日志日期 2027-01-01 显示冬月廿四·第53周、今日 80%/本周 69%、元旦节红标签、月历今天红圈、5/20 灰点、15 红点；频谱组件设置写 `widgets.spectrum=true` 启动后 `XianerShell.SpectrumWidget` 可见 rect `(1680,87) 480×144`，面板开关切换日志 `Spectrum: shown / desktop widget on / loopback capture started` → `capture stopped / hidden / desktop widget off` 且持久化；隐藏托盘右键 NVIDIA 设置日志 `HiddenTray: context menu 'NVIDIA 设置' [2] (name) at 3517,1912 -> ok`，截图 `m50_ctx_now.png` 显示 NVIDIA App / 退出菜单
- [x] 打包：`Xianer.exe` 1,232,384 B，`dist/Xianer-0.1.0-win64.zip` 598,350 B

## M33 — 灵动岛悬停直展、空闲缩回上沿 + 左时间右音乐跳动；隐藏托盘右键菜单改为原地弹出

- [x] 灵动岛悬停直达展开态：移除中间胶囊过渡（`WM_MOUSEMOVE` 时 `Sliver` 直接 `SetState(Expanded)` + `UpdateClockAndStats(true)`，不再进入 360×56 Capsule）；`WM_MOUSELEAVE` 统一 220 ms 后收回 Sliver；展开态点击面板空白处不再收起（避免悬停时闪烁），仅日历箭头/媒体按钮响应点击
- [x] 紧凑态重绘：Sliver 168×36 左侧时间（15/600 白）、右侧 5 根圆角音乐跳动条（播放时 `kTimerBars` 70 ms 驱动正弦起伏，紫色；暂停/未播放时低幅度灰白静止）
- [x] 不活动自动缩回上沿：无媒体播放且鼠标不在岛上时，Sliver 待 1.6 s 后 `kTimerSlide`（15 ms 步进、160 ms 时长）把窗口上移，只露 6 逻辑 px 圆角底边（`kTuckPeek`）；有音乐开始播放或鼠标碰到露出的细边则滑出/展开（`Island: tuck (auto hide to top edge)` / `Island: untuck (active)` / `Island: untuck (hover)`）；`Show()` 后 2.2 s 内无播放则缩回
- [x] 隐藏托盘图标右键菜单不再跳到右下角：`ContextMenuHiddenOnThread` 记录用户右键时的光标位置 → 打开溢出浮层后立刻把浮层挪到光标处 → 取目标图标 UIA 矩形并把浮层精确对齐到「图标中心 = 光标」→ 原地 `SendInput` 右键（光标全程不移动）→ 轮询新的 `#32768` 菜单窗口；菜单出现后用 `WindowPattern::Close` / `WM_CLOSE`（回退 `SW_HIDE`）收起浮层（不切换溢出按钮，菜单保留）；日志 `HiddenTray: context menu '...' [i] (name) at x,y -> ok (menu x,y wxh)`
- [x] 本地实测（3840×2160@150%）：空闲 `(1794,-45,252,54)` 仅露 9px 细边（截图 `m52_tucked.png`）；悬停细边日志 `untuck (hover)` → `sliver -> expanded`；离开 220 ms 回 Sliver、1.6 s 后 `tuck`；fakemedia 播放日志 `Media: playing ...` → `untuck (active)` 滑出、截图 `m52_sliver_playing.png`（左「20:02」右 5 根紫条）；播放中悬停展开/离开保持 Sliver（截图）、停止后 1.6 s 缩回；隐藏托盘右键 Xianer 托盘图标两次均日志 `at 2236,1884 -> ok (menu 2236,1425 381x459)`（菜单底边贴光标、向上翻转，光标不动），左键激活 `HiddenTray: activate 'Xianer' [0] (name) -> ok` 正常，截图 `m52_ctx_xianer.png`；`XianerSettingsTests` all passed
- [x] 打包：`Xianer.exe` 1,236,480 B，`dist/Xianer-0.1.0-win64.zip` 600,773 B

## M34 — 隐藏托盘右键不再露出溢出浮层；灵动岛 SMTC 关联修复（枚举全部会话 + 网易云 SMTC 开关）

- [x] 隐藏托盘图标右键「多弹一层隐藏托盘图标」修复：`ContextMenuHiddenOnThread` 在溢出浮层一创建就用 `SetWindowRgn` 把浮层裁成左上角 1×1 区域（窗口区域非空，UIA 仍可枚举、仍参与命中测试），移到光标处对齐后再把区域改成光标下 3×3 像素——浮层几乎不可见但指针仍命中目标图标；`SendInput` 原地右键弹出真实菜单后 `dismissFlyout()` 依次 `WindowPattern::Close` → `WM_CLOSE` → `SW_HIDE` 收起浮层，最后在窗口不可见时 `SetWindowRgn(fly, nullptr, TRUE)` 还原区域（避免下次系统或镜像捕获打开溢出浮层时仍被裁掉）；菜单等待上限 900→450 ms
- [x] 实测（3840×2160@150%）：右键隐藏图标后 0.15/0.3/0.45 s 截图无浮层（对比修复前 0–0.9 s 可见整块隐藏图标网格）；`HiddenTray: context menu 'NVIDIA 设置' [2] (name) at 2395,1887 -> ok (menu 2396,1887 254x89)`、`'小皮系统' [6] at 2296,1942 -> ok`、`'网易云音乐 红昭愿 - 单循' [3] at 2445,1870 -> ok`；菜单底边贴光标、光标不动；之后镜像抓取 `HiddenTray: captured 11 icon(s) from 351x231 flyout` 正常
- [x] 灵动岛未关联音乐根因：①网易云音乐 3.1.41 默认关闭 SMTC（设置 → 系统 → 开启SMTC），系统 SMTC 会话列表为 0；②`GetCurrentSession()` 在多会话/浏览器并存时可能为 null 或旧会话。已在网易云音乐设置里勾选「开启SMTC（开启后播放信息同步到系统菜单栏及壁纸等第三方软件）」并恢复其窗口到托盘（播放不中断）
- [x] `media_session.cpp`：`QueryState` 改为 `GetSessions()` 枚举全部会话（`Size()/GetAt(i)`，规避 MSVC 对 C++/WinRT 迭代器的 C3779），按「正在播放且是上次选中的应用 > 正在播放且有标题 > 正在播放 > 上次应用 > 有标题 > 首个」挑选；`Impl` 新增 `lastAumid_`（选择稳定）与 `lastSessionsSig_`（会话集合变化时写日志 `Media: sessions N [aumid:playing:标题; …]`，含 `GetSessions` 异常码）；空列表回退 `GetCurrentSession()`；`Start` 清空新状态
- [x] 无时长（网易云 SMTC 不上报 timeline）时展开态不再画空进度条/时间，避免看似卡在 0%
- [x] 实测：启用后日志 `Media: sessions 1 [cloudmusic.exe:playing:红昭愿; ]`、`Media: playing '红昭愿' - '单循' (cloudmusic.exe) 0s/0s art=3258`，`Island: untuck (active)`；紧凑态截图 `m53_island_final.png`（左 20:23、右 5 根紫色跳动条）；展开态截图 `m53_island_expanded.png`（专辑封面 + 标题/歌手 + 三个纯白按钮，无空进度条）；网易云主窗口隐藏回托盘后重启 Xianer 仍能识别播放；`XianerSettingsTests` all passed
- [x] 打包：`Xianer.exe` 1,243,136 B，`dist/Xianer-0.1.0-win64.zip` 605,649 B

## M35 — 隐藏托盘图标右键：菜单窗口通用识别 + 迟到图标 tooltip 兜底隐藏

- [x] 菜单窗口识别：`FindNewMenuProc` 原来只认 `#32768`，ChatGPT / WorkBuddy（Electron 的 `Chrome_WidgetWin_*`）、网易云（`MenuWnd`）、Qt 托盘应用（`Qt5QWindowPopup*`）的菜单窗口识别不到（日志 `menu 0,0 0x0`、白等 450 ms）。改为「右键后新出现的可见顶层窗口、尺寸 ≥ 80×75（排除溢出浮层自身、63 px 高的 Xaml tooltip 与约 12×14 的 XAML 碎片）」；等待上限 550 ms，检测到即停止等待。实测 10 个隐藏图标全部弹出菜单并记录 `menu x,y wxh`（Xianer `#32768` 381×459、ChatGPT `Chrome_WidgetWin_1` 366×484、网易云 `MenuWnd` 315×554、蓝牙 `#32768` 299×330 等），菜单出现 0.41–0.62 s（原 0.6–0.9 s）
- [x] 图标 tooltip：右键后溢出浮层里被点图标会迟到（约 1.2–1.3 s）弹出 explorer 的图标名 tooltip（63 px 高 `Xaml_WindowedPopupClass`，在光标上方挂着不动，看起来像空菜单）。现在右键送达后 24 ms 就把溢出浮层重新缩回 1×1，并去掉多余的 `SetCursorPos`/睡眠把光标停在 3×3 上的时间压到 30 ms；若 tooltip 仍迟到，流程末尾 700 ms 内轮询同窗口特征（Xaml_WindowedPopupClass、40–100 px 高、距光标 420 px 内、新出现）→ `ShowWindow(SW_HIDE)` 并记日志 `HiddenTray: hid stray icon tooltip`。实测 10 个图标全部菜单正常、tooltip 出现即被藏掉（截图 `m60_chatgpt_menu.png` / `m60_chatgpt_late.png`：ChatGPT 菜单完整、无小框残留）
- [x] 测试：`XianerSettingsTests` all passed；`m59_loop.py` 遍历 10 个隐藏图标右键全部出菜单；日志 `HiddenTray: context menu 'ChatGPT' [3] (name) at 2452,1889 -> ok (menu 2415,1460 366x484)`
- [x] 打包：`Xianer.exe` 1,244,160 B，`dist/Xianer-0.1.0-win64.zip` 606,297 B

## M36 — 频谱组件按旧版桌面频谱重做（86 柱 / 4096 FFT / 连续柱体+暗缝+倒影 / 可拖动缩放透明底）；灵动岛 100% 不透明；开始菜单/启动台/上拉框互斥

- [x] 频谱参考旧版重做：`services/spectrum.h/.cpp` 重写为旧版 `AudioSpectrum.cs` 算法——`kSpectrumFftSize=4096`、`kSpectrumBands=86`、55 Hz–13 kHz 对数分频、去直流 + Hann 窗、`refMag = 0.433·N` 校准 dBFS、1 kHz 以上 +3 dB/oct 粉噪倾斜（封顶 +12 dB）；`SpectrumCapture::Impl` 完整移植 `ComputeBands`：静音判定（峰值 < −55 dBFS → 底线 0.03 并归零）、dB 快起慢落（0.56/0.28）、低频 kick 包络（衰减 0.80）、相对 ±2 段局部包络的对比度映射（起点 1.5 dB、跨度 10.5 dB、Gamma 1.35）、前 4 段另按全帧峰值映射、1-2-1 邻域平滑（0.55）、鼓点弹起 +14%、重力动态（RiseK 0.70、FallStep 0.040、Gravity 4.6）；16 ms FFT 节奏，静音超时日志 `Spectrum: silent, capture idle`
- [x] `shell/spectrum_widget.h/.cpp` 重写：560×185 逻辑像素、86 柱、柱间距 1、`baseY = H−41`、`maxH = baseY−10`、倒影从 `baseY+5` 起 4 段渐隐、每 8 px 一条 1.2 px 暗缝 `rgba(6,6,10,150)`、柱体 alpha 225、柱顶 3 px alpha 255、静音 3 px 细条 + 倒影细条；颜色 `Hsl(320 − 285·i/(n−1), 0.93, 0.56)`；`ALIASED` 抗锯齿；显示层 0.92/0.82 跟随平滑；保留拖动/滚轮 ±10%/右下角等比缩放/右键菜单，`SpectrumWidgetSettings{opacity, offsetX, offsetY, scale}` 持久化 `widgets.spectrum_opacity/offset_x/offset_y/scale`
- [x] 面板「桌面组件」页：尺寸行（− / 100% / +，点数值归 100%）、透明度滑杆（0%=完全透明，复用 `renderOpacityRow`/`renderOffsetRow` 与 `kSurfaceItemSpectrum=2`）：实测 `size +2 → 120%`、`slider → 40%`、`横向/纵向 + → 8`、`点数值 → 归零/归 100%`、`size − → 90%`、滑杆最左 → 0%
- [x] 频谱实测（3840×2160@150%）：默认 `(1500,87,840×278)`；播放扫频 WAV 截图 `m63_loud.png`（220/660/2400 Hz 三处山丘峰 + 彩虹柱 + 倒影，其余柱伏底虚线），停止后 `m63_after.png` 回落到 3 px 虚线 + 淡倒影；拖动 → offset 80,43；滚轮 +2 → 120% 中心不动 `(1536,125,1008×333)`；右键菜单项 `放大/缩小/重置大小与位置/✓透明背景/打开设置…/隐藏频谱组件`（`m63_menu.png`）；透明背景切换 opacity 60 截图 `m63_bg60.png`；右下角拖拽 → 111%、左上角不动；重置 → `(1500,87,840×278)`；`XianerSettingsTests` all passed（`TestSpectrum` 改为 `SpectrumComputeDb`/`SpectrumBandCenterHz`：静音 < −120 dBFS、1 kHz/4 kHz 峰值频段、−80 dBFS 极小信号、非法输入、中心频率单调）
- [x] 灵动岛不透明度：`DrawExpanded` 渐变底与 `Render` Sliver/Capsule 胶囊底去掉 0.96/0.985/0.82 的 alpha 上限，直接乘 `SurfaceOpacityFactor(style_.opacity)`；`island.opacity=100` 实测像素 `(18,20,28)`（完全不透明，截图 `m63_island_collapsed.png`），0% 完全透明
- [x] 开始菜单 / 启动台 / 右侧上拉框互斥：Dock 开始菜单按钮先 `launchpad_->Hide()`、`trayPanel_->Hide()` 再 `mirror_->OpenStartMenu(bar)`；`ShowLaunchpad` 先 `trayPanel_->Hide()`、`mirror_->CloseStartMenu()`；`ToggleTrayPanel`（仅未打开时）先 `launchpad_->Hide()`、`mirror_->CloseStartMenu()`；`TaskbarMirror::CloseStartMenu()` 投递 `kMsgStartMenuClose`，镜像线程 `CloseStartMenuIfOpen()` 用 UIA StartButton Toggle 关掉开始菜单并日志 `Start: close requested by overlay switch -> closed|not open`
- [x] 互斥实测（三个方向六个组合）：启动台 ↔ 上拉框（`Launchpad: hidden` / `TrayPanel: show`，反向 `TrayPanel: hidden` / `Launchpad: open`）；启动台 → 开始菜单（`Launchpad: hidden` + `Start: toggle via Win key`）；开始菜单 → 启动台（`Start: close requested by overlay switch -> closed`）；开始菜单 → 上拉框（`Start: close requested by overlay switch -> closed` + `TrayPanel: show`）；上拉框 → 开始菜单（`TrayPanel: hidden` + `Start: toggle via Win key`）
- [x] 打包：`Xianer.exe` 1,265,152 B，`dist/Xianer-0.1.0-win64.zip` 618,173 B

## M37 — 桌面图标换成白色四叶风扇黑色圆角方块

- [x] `res/app.png`（1024² RGBA）与 `res/app.ico`（256/128/64/48/32/24/16）由用户提供的 `icon_1024.png`（白风扇黑底）生成：内容缩到 912×912 居中贴 (56,56)，4× 超采样圆角矩形蒙版（圆角半径 190，与旧图标同几何），圆角外完全透明；资源 id `101` 随之重建进 `Xianer.exe`（提取 exe 图标截图 `m37_exe_icon.png` 确认为新图标）
- [x] 说明：桌面快捷方式沿用 exe 内嵌图标，Windows 图标缓存刷新/重新固定快捷方式后更新
- [x] 打包：`Xianer.exe` 1,247,744 B，`dist/Xianer-0.1.0-win64.zip` 600,607 B

## M38 — 面板显示在任务栏 + 最小化收进托盘（去掉左下角黑条）；灵动岛不活动直销上沿、悬停直展、不显示小岛

- [x] 面板进任务栏：`PanelWindow::EnsureWindow` 的扩展样式由 `WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW` 改为 `WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW`（工具窗口没有任务栏按钮，最小化会缩成屏幕左下角一条黑色标题条），打开面板后镜像日志 `Dock: running items 6 -> 11 dock items`、`Dock: icon ready 'Xianer.exe' (85x85)`，Dock 镜像任务栏里出现带新风扇图标的 Xianer 运行项（截图 `m38_dock_open.png` / 放大 `m38_dock_icon_zoom.png`）
- [x] 最小化到托盘：`ActMinimize`（顶栏 – 按钮）与 `WM_SYSCOMMAND SC_MINIMIZE`（任务栏按钮/Alt+Space/Win+Down）统一调用 `PanelWindow::Hide()` 隐藏窗口并写日志 `Panel: minimized to hidden tray`；实测点击 – 后 `IsWindowVisible=false`、`Panel: hidden` + `Panel: minimized to hidden tray`，左下角无黑条（截图 `m38_bottomleft.png` / `m38_bottomleft2.png`），再次 `Xianer.exe --panel` 或点击托盘图标恢复窗口
- [x] 镜像任务栏图标兜底：`MirrorIconSourceForAumid` 对「AUMID 本身就是存在的文件路径」（经典桌面应用的任务栏 AutomationId = exe 路径，如 Xianer 自己）直接返回该路径作为图标来源，不再拼 `shell:AppsFolder\` 导致 `Icon: SHCreateItemFromParsingName(...) failed (0x80070002)`；其他 AUMID 逻辑不变
- [x] 灵动岛不显示小岛、细边悬停直展：`IslandWindow::Show` 启动即缩回上沿（`slide_=slideTarget_=1`，日志 `Island: shown (tucked to top edge)`），小岛只在有音乐播放（活动）时由 `kMsgMedia` 滑出；`CollapseFromExpanded()` 在鼠标离开展开面板后：播放中回 `Sliver`，不播放直接收成上沿细边（`slide_=1`，日志 `Island: state expanded -> sliver tucked (no sliver shown)`），不再先显示小岛再缩回；`CursorInHoverZone()` 把「屏幕顶 → 展开面板底」整条区域算作悬停区，`kTimerCollapse` 在指针仍处该区域时每 80 ms 复查并保持展开（避免从细边展开时指针还在面板上沿外被误判离开而大小岛来回跳）
- [x] 实测（3840×2160@150%）：启动后 `Island` rect `(1794,-45,252,54)`（仅露细边、日志 `tucked to top edge`）；鼠标移到上沿细边 `(1920,4)` 立即变 `(1215,15,1410,348)`（日志 `untuck (hover)`、`state sliver -> expanded`），停留 2 s 不回缩；移入面板保持展开；移出后 220 ms 直接回 `(1794,-45,252,54)`（日志 `state expanded -> sliver tucked (no sliver shown)`），全程无 sliver 中间态；`XianerSettingsTests` all passed
- [x] 打包：`Xianer.exe` 1,249,280 B，`dist/Xianer-0.1.0-win64.zip` 601,795 B

## M39 — 面板最小化到任务栏、任务栏项点击切换、关闭收进隐藏托盘

- [x] 按用户澄清调整面板行为：`ActMinimize` 恢复为正常 `ShowWindow(SW_MINIMIZE)`（日志 `Panel: minimized to taskbar`），移除 `WM_SYSCOMMAND SC_MINIMIZE` 拦截——窗口已是 `WS_EX_APPWINDOW`，最小化后任务栏/Dock 镜像项保留；`ActClose` 与 `WM_CLOSE`（× / Alt+F4）调用 `Hide()` 收进隐藏托盘（日志 `Panel: closed to hidden tray`）；恢复由托盘图标左键、桌面快捷方式或点击任务栏项完成
- [x] 任务栏/Dock 项点击切换：`TaskbarMirror::Impl::ActivateOnThread` 对「id 是存在的 exe 路径」补 `FindTopLevelWindowForExe(id)`，并在自己进程（`GetModuleFileNameW == id`）时显式取 `XianerShell.Panel`（它被 `IsAppWindow` 跳过名单排除）；找到窗口后走 `ActivateTopLevelWindow`：最小化 → 还原置前，已在最前 → 最小化，否则切过去
- [x] 实测（3840×2160@150%）：面板最小化日志 `Panel: minimized to taskbar`、`IsIconic=true`、左下角无黑条（`m39_bottomleft_min.png`）；Dock 点击 Xianer 项日志 `Mirror: activate '<exe path>' -> hwnd ... ok` → 还原且前台（`iconic=false`、前台窗口为面板）→ 再点 → 最小化（`iconic=true`）→ 再点 → 还原；点 × 关闭日志 `Panel: hidden` + `Panel: closed to hidden tray`、`IsWindowVisible=false`，Dock 镜像稍后刷新为 5 running items（`Dock: running items 5 -> 10 dock items`）；`XianerSettingsTests` all passed
- [x] 打包：`Xianer.exe` 1,249,792 B，`dist/Xianer-0.1.0-win64.zip` 601,981 B