#include "shell/launchpad_window.h"

#include <objbase.h>
#include <shellapi.h>
#include <windowsx.h>

#include <d2d1_1helper.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <utility>

#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kClass[] = L"XianerShell.Launchpad";
constexpr float kWidth = 1240.0f;
constexpr float kHeight = 800.0f;
constexpr int kCols = 7;
constexpr int kRows = 4;
constexpr int kPerPage = kCols * kRows;
constexpr float kCellW = 156.0f;
constexpr float kCellH = 150.0f;
constexpr float kGridX = 74.0f;   // (1240 - 7*156) / 2
constexpr float kGridY = 100.0f;
constexpr float kIconBox = 96.0f;
constexpr float kIconArt = 64.0f;
constexpr float kTileHoverH = 132.0f;
constexpr UINT kMsgIconReady = WM_APP + 400;
constexpr UINT_PTR kTimerAnim = 1;
constexpr UINT_PTR kTimerFocus = 2;
constexpr UINT kFocusPollMs = 120;
constexpr ULONGLONG kAppsCacheMs = 2000;

D2D1_COLOR_F Rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }
D2D1_COLOR_F White(float a) { return D2D1::ColorF(1.0f, 1.0f, 1.0f, a); }

ULONGLONG NowTick() { return GetTickCount64(); }

std::wstring Lower(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

D2D1_RECT_F TileRect(int slot) {
    const float x = kGridX + static_cast<float>(slot % kCols) * kCellW;
    const float y = kGridY + static_cast<float>(slot / kCols) * kCellH;
    return D2D1::RectF(x, y, x + kCellW, y + kTileHoverH);
}

}  // namespace

LaunchpadWindow::LaunchpadWindow(HINSTANCE hinst) : hinst_(hinst) {}

LaunchpadWindow::~LaunchpadWindow() {
    StopWorker();
    ReleaseRenderer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kClass, hinst_);
}

float LaunchpadWindow::DpiScale() const { return scale_ > 0.0f ? scale_ : 1.0f; }

void LaunchpadWindow::UpdateScaleFor(const MonitorInfo& m) {
    monitor_ = m.handle;
    dpi_ = m.dpiX ? m.dpiX : 96;
    scale_ = UiFitScale(dpi_, RectWidth(m.work), RectHeight(m.work), kWidth, kHeight);
    UpdateIconPixels();
}

// 图标提取尺寸跟随当前缩放：屏幕上图标画成 kIconArt(=64) 逻辑 px，即 64*scale 物理像素；
// 按同一尺寸提取位图后图集 1:1 绘制，不再被 D2D 放大（旧代码固定 72px，150% 下放大 1.33 倍）。
void LaunchpadWindow::UpdateIconPixels() {
    const int px = std::clamp(static_cast<int>(std::lround(kIconArt * DpiScale())), 32, 256);
    if (px == iconPx_) return;
    iconPx_ = px;
    // 尺寸变化后旧精灵作废：清空映射并释放图集，重开时按新尺寸重新排队（加锁避免与图标线程竞争）
    icons_.clear();
    requested_.clear();
    atlas_.Release();
}

RECT LaunchpadWindow::WorkArea() const {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor_ && GetMonitorInfoW(monitor_, &mi)) return mi.rcWork;
    return PrimaryMonitor().work;
}

bool LaunchpadWindow::EnsureWindow() {
    if (hwnd_) return true;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &LaunchpadWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        log::Line(L"Launchpad: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    hwnd_ = CreateWindowExW(exStyle, kClass, L"Xianer Launchpad", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr,
                            hinst_, this);
    if (!hwnd_) log::Line(L"Launchpad: CreateWindowEx failed: %lu", GetLastError());
    return hwnd_ != nullptr;
}

bool LaunchpadWindow::EnsureRenderer() {
    if (renderer_ && surface_.valid()) return true;
    ReleaseRenderer();
    auto renderer = std::make_unique<Renderer>();
    if (!renderer->Init(hwnd_)) {
        log::Line(L"Launchpad: renderer init failed");
        return false;
    }
    if (!text_.Init()) {
        log::Line(L"Launchpad: DirectWrite init failed");
        return false;
    }
    renderer_ = std::move(renderer);
    if (!RecreateSurface()) {
        ReleaseRenderer();
        return false;
    }
    return true;
}

bool LaunchpadWindow::RecreateSurface() {
    if (!renderer_ || !hwnd_) return false;
    surface_.Destroy();
    pages_[0].Destroy();
    pages_[1].Destroy();
    const float s = DpiScale();
    const UINT w = static_cast<UINT>(std::lround(kWidth * s));
    const UINT h = static_cast<UINT>(std::lround(kHeight * s));
    // 视觉层级：DirectComposition 中先 AddVisual 的子视觉叠在上面，所以先建两块页面表面，
    // 最后建外框表面（外框在最底层，页面磁贴显示在其上方）。
    for (int i = 0; i < 2; ++i) {
        if (!pages_[i].Create(*renderer_, w, h)) {
            log::Line(L"Launchpad: page surface %d create failed (%ux%u)", i, w, h);
            pages_[0].Destroy();
            pages_[1].Destroy();
            return false;
        }
        // 两块页面表面创建后先停在右侧屏外，由 ResetPageView/翻页动画摆位
        pages_[i].visual()->SetTransform(D2D1::Matrix3x2F::Translation(static_cast<float>(w), 0.0f));
    }
    if (!surface_.Create(*renderer_, w, h)) {
        log::Line(L"Launchpad: surface create failed (%ux%u)", w, h);
        pages_[0].Destroy();
        pages_[1].Destroy();
        return false;
    }
    curSlot_ = 0;
    return true;
}

void LaunchpadWindow::ReleaseRenderer() {
    if (hwnd_ && animating_) KillTimer(hwnd_, kTimerAnim);
    animating_ = false;
    animDir_ = 0;
    iconsDirty_ = false;
    icons_.clear();
    atlas_.Release();
    pages_[0].Destroy();
    pages_[1].Destroy();
    surface_.Destroy();
    renderer_.reset();
    chromeHots_.clear();
    hots_.clear();
}

RECT LaunchpadWindow::PlacementRect(const RECT& work) const {
    const int w = static_cast<int>(std::lround(kWidth * scale_));
    const int h = static_cast<int>(std::lround(kHeight * scale_));
    const int margin = static_cast<int>(std::lround(8.0f * scale_));
    const int gap = static_cast<int>(std::lround(10.0f * scale_));
    int x = work.left + (RectWidth(work) - w) / 2;  // 水平居中（Dock 同样居中）
    // 上拉位置：底边贴近 Dock 条带上沿（没有 Dock 锚点时贴工作区底边），不再屏幕居中
    int y = (hasAnchor_ ? anchor_.top : work.bottom) - gap - h;
    if (x < work.left + margin) x = work.left + margin;
    if (x + w > work.right - margin) x = work.right - margin - w;
    if (y < work.top + margin) y = work.top + margin;
    return RECT{x, y, x + w, y + h};
}

void LaunchpadWindow::PlaceWindow() {
    if (!hwnd_) return;
    const RECT rc = PlacementRect(WorkArea());
    SetWindowPos(hwnd_, HWND_TOPMOST, rc.left, rc.top, RectWidth(rc), RectHeight(rc), SWP_NOACTIVATE);
}

void LaunchpadWindow::ApplyDpiChange(UINT newDpi, const RECT* suggested) {
    if (!hwnd_ || !visible_) return;
    const MonitorInfo target = suggested ? MonitorForRect(*suggested) : MonitorForWindow(hwnd_);
    const UINT oldDpi = dpi_;
    monitor_ = target.handle;
    dpi_ = newDpi ? newDpi : target.dpiX;
    if (!dpi_) dpi_ = 96;
    const RECT work = WorkArea();
    scale_ = UiFitScale(dpi_, RectWidth(work), RectHeight(work), kWidth, kHeight);
    UpdateIconPixels();
    const RECT rc = PlacementRect(work);
    const int w = RectWidth(rc);
    const int h = RectHeight(rc);
    SetWindowPos(hwnd_, HWND_TOPMOST, rc.left, rc.top, w, h, SWP_NOACTIVATE);
    if (renderer_) {
        // 图标位图与渲染器仍有效，只需按新尺寸重建三块表面并重画当前页
        if (RecreateSurface()) {
            ResetPageView();
            EnsurePageIcons();
        }
    }
    log::Line(L"Launchpad: dpi %u -> %u on '%ls' (%dx%d, scale %.2f)", oldDpi, dpi_, target.device.c_str(), w, h,
              scale_);
}

void LaunchpadWindow::HandleDisplayChange() {
    if (!hwnd_ || !visible_) return;
    const MonitorInfo target = MonitorForWindow(hwnd_);
    monitor_ = target.handle;
    dpi_ = target.dpiX ? target.dpiX : 96;
    const RECT work = WorkArea();
    scale_ = UiFitScale(dpi_, RectWidth(work), RectHeight(work), kWidth, kHeight);
    UpdateIconPixels();
    const RECT rc = PlacementRect(work);
    const int w = RectWidth(rc);
    const int h = RectHeight(rc);
    SetWindowPos(hwnd_, HWND_TOPMOST, rc.left, rc.top, w, h, SWP_NOACTIVATE);
    if (renderer_) {
        if (!RecreateSurface()) return;
        ResetPageView();
        EnsurePageIcons();
    }
    log::Line(L"Launchpad: display change on '%ls' (%dx%d, scale %.2f)", target.device.c_str(), w, h, scale_);
}

// ---------------------------------------------------------------------------
// 应用列表与分页
// ---------------------------------------------------------------------------

void LaunchpadWindow::EnsureApps() {
    const ULONGLONG now = NowTick();
    if (!apps_.empty() && appsScannedAt_ != 0 && now - appsScannedAt_ < kAppsCacheMs) return;
    apps_ = ScanDesktopApps();
    appsScannedAt_ = now;
    log::Line(L"Launchpad: scanned %zu desktop shortcut(s)", apps_.size());
}

void LaunchpadWindow::ApplyFilter() {
    order_.clear();
    const std::wstring q = Lower(query_);
    order_.reserve(apps_.size());
    for (int i = 0; i < static_cast<int>(apps_.size()); ++i) {
        if (q.empty() || Lower(apps_[static_cast<size_t>(i)].name).find(q) != std::wstring::npos) {
            order_.push_back(i);
        }
    }
    const int pages = PageCount();
    if (page_ >= pages) page_ = pages - 1;
    if (page_ < 0) page_ = 0;
}

int LaunchpadWindow::PageCount() const {
    if (order_.empty()) return 1;
    return (static_cast<int>(order_.size()) + kPerPage - 1) / kPerPage;
}

void LaunchpadWindow::SetPage(int page) {
    const int pages = PageCount();
    if (page < 0) page = pages - 1;
    if (page >= pages) page = 0;
    if (page == page_) return;
    if (!renderer_) {
        page_ = page;
        hovered_ = -1;
        return;
    }
    if (animating_) FinishPageSlide();
    const int oldPage = page_;
    int dir = page > oldPage ? 1 : -1;
    if (oldPage == pages - 1 && page == 0) dir = 1;
    if (oldPage == 0 && page == pages - 1) dir = -1;

    page_ = page;
    hovered_ = -1;
    // 新页先完整渲染到目标槽位（此时它在屏外），然后只移动视觉做过渡
    const int toSlot = 1 - curSlot_;
    if (pages_[toSlot].valid()) RenderPage(pages_[toSlot], page_);
    RenderChrome();
    RebuildHots();
    EnsurePageIcons();
    StartPageSlide(dir);
    log::Line(L"Launchpad: page slide %d -> %d (%ls)", oldPage + 1, page_ + 1, dir > 0 ? L"next" : L"prev");
}

void LaunchpadWindow::EnsurePageIcons() {
    if (!renderer_ || !visible_) return;
    const int total = static_cast<int>(order_.size());
    const int pages = PageCount();
    if (total == 0) return;
    std::vector<IconJob> batch;
    // 当前页优先排队，随后按「下一页、再下一页……」预取其余页面的图标：
    // 翻页过渡时新页已经带图标，不会一边滑动一边补图。
    for (int step = 0; step < pages; ++step) {
        const int p = (page_ + step) % pages;
        const int begin = p * kPerPage;
        const int end = std::min<int>(begin + kPerPage, total);
        for (int pos = begin; pos < end; ++pos) {
            const int appIndex = order_[static_cast<size_t>(pos)];
            auto have = icons_.find(appIndex);
            if (have != icons_.end()) {
                if (atlas_.Alive(have->second)) continue;
                icons_.erase(have);          // 图集页被回收：重新排队（内存/磁盘缓存命中，不用重新提取）
                requested_.erase(appIndex);
                have = icons_.end();
            }
            if (!requested_.insert(appIndex).second) continue;
            IconJob job;
            job.generation = iconGen_;
            job.index = appIndex;
            job.sizePx = iconPx_;
            job.path = apps_[static_cast<size_t>(appIndex)].path;
            batch.push_back(std::move(job));
        }
    }
    if (batch.empty()) return;
    {
        std::lock_guard lk(iconMutex_);
        for (IconJob& job : batch) jobs_.push_back(std::move(job));
    }
    iconCv_.notify_one();
}

void LaunchpadWindow::HandleQueryChar(wchar_t ch) {
    if (ch < 0x20 || ch == 0x7F) return;
    if (query_.size() >= 32) return;
    query_.push_back(ch);
    page_ = 0;
    hovered_ = -1;
    ApplyFilter();
    EnsurePageIcons();
    ResetPageView();
}

void LaunchpadWindow::HandleQueryBackspace() {
    if (query_.empty()) return;
    if (query_.size() >= 2) {
        const wchar_t last = query_.back();
        const wchar_t prev = query_[query_.size() - 2];
        if (last >= 0xDC00 && last <= 0xDFFF && prev >= 0xD800 && prev <= 0xDBFF) query_.pop_back();
    }
    query_.pop_back();
    page_ = 0;
    hovered_ = -1;
    ApplyFilter();
    EnsurePageIcons();
    ResetPageView();
}

void LaunchpadWindow::Launch(int itemIndex) {
    if (itemIndex < 0 || itemIndex >= static_cast<int>(apps_.size())) return;
    const AppEntry& app = apps_[static_cast<size_t>(itemIndex)];
    const HINSTANCE r = ShellExecuteW(nullptr, L"open", app.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    log::Line(L"Launchpad: launch '%ls' -> %lld", app.path.c_str(), static_cast<long long>(reinterpret_cast<INT_PTR>(r)));
    Hide();
}

// ---------------------------------------------------------------------------
// 翻页过渡（合成器位移）
// ---------------------------------------------------------------------------

void LaunchpadWindow::ApplyPageOffsets(float fromXLogical, float toXLogical) {
    if (!renderer_) return;
    const float s = DpiScale();
    if (pages_[curSlot_].valid())
        pages_[curSlot_].visual()->SetTransform(D2D1::Matrix3x2F::Translation(fromXLogical * s, 0.0f));
    if (pages_[1 - curSlot_].valid())
        pages_[1 - curSlot_].visual()->SetTransform(D2D1::Matrix3x2F::Translation(toXLogical * s, 0.0f));
}

void LaunchpadWindow::ResetPageView() {
    if (hwnd_ && animating_) KillTimer(hwnd_, kTimerAnim);
    animating_ = false;
    animDir_ = 0;
    iconsDirty_ = false;
    curSlot_ = 0;
    if (!renderer_) return;
    RenderPage(pages_[0], page_);
    ApplyPageOffsets(0.0f, kWidth);  // 备用页停在右侧屏外
    RenderChrome();
    RebuildHots();
    renderer_->Commit();
}

void LaunchpadWindow::StartPageSlide(int dir) {
    if (!renderer_ || !pages_[0].valid() || !pages_[1].valid()) {
        ResetPageView();
        return;
    }
    animating_ = true;
    animDir_ = dir;
    animStartMs_ = NowTick();
    iconsDirty_ = false;
    ApplyPageOffsets(0.0f, static_cast<float>(dir) * kWidth);
    renderer_->Commit();
    SetTimer(hwnd_, kTimerAnim, 15, nullptr);
}

void LaunchpadWindow::OnAnimTick() {
    if (!animating_ || !renderer_) {
        FinishPageSlide();
        return;
    }
    const float t = static_cast<float>(NowTick() - animStartMs_) / static_cast<float>(kPageAnimMs);
    if (t >= 1.0f) {
        FinishPageSlide();
        return;
    }
    const float eased = LaunchpadEaseOutCubic(t);
    float fromX = 0.0f;
    float toX = 0.0f;
    LaunchpadSlideOffsets(eased, animDir_, kWidth, &fromX, &toX);
    ApplyPageOffsets(fromX, toX);
    renderer_->Commit();
}

void LaunchpadWindow::FinishPageSlide() {
    if (!animating_) return;
    animating_ = false;
    animDir_ = 0;
    if (hwnd_) KillTimer(hwnd_, kTimerAnim);
    curSlot_ = 1 - curSlot_;
    const bool redraw = iconsDirty_ || hovered_ >= 0;  // 动画期间到位的图标 / 悬停高亮补画到新页
    iconsDirty_ = false;
    if (!renderer_) return;
    ApplyPageOffsets(0.0f, kWidth);
    if (redraw) RenderPage(pages_[curSlot_], page_);
    renderer_->Commit();
}

void LaunchpadWindow::ApplyHover(int found) {
    if (found == hovered_) return;
    const int prev = hovered_;
    hovered_ = found;
    if (animating_ || !renderer_) return;
    const int chromeCount = static_cast<int>(chromeHots_.size());
    const bool chromeChanged = (prev >= 0 && prev < chromeCount) || (found >= 0 && found < chromeCount);
    const bool pageChanged = prev >= chromeCount || found >= chromeCount;
    if (chromeChanged) RenderChrome();
    if (pageChanged) RenderPage(pages_[curSlot_], page_);
    if (chromeChanged || pageChanged) renderer_->Commit();
}

// ---------------------------------------------------------------------------
// 图标线程
// ---------------------------------------------------------------------------

void LaunchpadWindow::StartWorker() {
    if (workerThread_.joinable()) return;
    {
        std::lock_guard lk(iconMutex_);
        workerStop_ = false;
    }
    workerThread_ = std::thread([this]() { WorkerMain(); });
}

void LaunchpadWindow::StopWorker() {
    {
        std::lock_guard lk(iconMutex_);
        workerStop_ = true;
        jobs_.clear();
        prunePending_ = false;
    }
    iconCv_.notify_all();
    if (workerThread_.joinable()) workerThread_.join();
    std::lock_guard lk(iconMutex_);
    ready_.clear();
}

void LaunchpadWindow::WorkerMain() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int memHits = 0;
    int diskHits = 0;
    int extracted = 0;
    auto flushStats = [&]() {
        if (memHits || diskHits || extracted) {
            log::Line(L"Launchpad: icon worker (%d memory hit(s), %d disk hit(s), %d extracted)", memHits, diskHits,
                      extracted);
            memHits = diskHits = extracted = 0;
        }
    };
    for (;;) {
        // 已卸载应用留下的缓存文件在图标线程清理（文件 I/O 不留在 UI 线程）
        bool doPrune = false;
        std::vector<std::wstring> keep;
        int keepPx = 0;
        {
            std::lock_guard lk(iconMutex_);
            if (prunePending_) {
                prunePending_ = false;
                doPrune = true;
                keep.swap(prunePaths_);
                keepPx = pruneSizePx_;
            }
        }
        if (doPrune) {
            const AssetDiskCache disk(AssetKind::Icon, keepPx);
            const size_t removed = disk.Prune(keep);
            if (removed > 0) log::Line(L"Launchpad: icon cache pruned %zu stale file(s)", removed);
        }

        IconJob job;
        {
            std::unique_lock lk(iconMutex_);
            if (jobs_.empty()) flushStats();
            iconCv_.wait(lk, [this]() { return workerStop_ || !jobs_.empty() || prunePending_; });
            if (workerStop_) break;
            if (jobs_.empty()) continue;  // 只有清理请求
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }

        // 通用图标缓存：内存 LRU → 磁盘 → Shell 提取；命中前两者都不调用 IShellItemImageFactory
        IconPixels px;
        const uint64_t stamp = AssetFileStamp(job.path);
        const AssetDiskCache disk(AssetKind::Icon, job.sizePx);
        const AssetHit hit = SharedAssetCache().Load(AssetKind::Icon, job.path, job.sizePx, stamp, px, &disk);
        if (hit == AssetHit::Memory) {
            ++memHits;
        } else if (hit == AssetHit::Disk) {
            ++diskHits;
        } else {
            ExtractShellIcon(job.path, job.sizePx, px);
            ++extracted;
            if (!px.empty()) SharedAssetCache().Store(AssetKind::Icon, job.path, job.sizePx, stamp, px, &disk);
        }
        IconReady readyItem;
        readyItem.generation = job.generation;
        readyItem.index = job.index;
        readyItem.sizePx = job.sizePx;
        readyItem.path = std::move(job.path);
        readyItem.px = std::move(px);
        bool post = false;
        {
            std::lock_guard lk(iconMutex_);
            if (workerStop_) break;
            ready_.push_back(std::move(readyItem));
            post = true;
        }
        if (post && hwnd_) PostMessageW(hwnd_, kMsgIconReady, 0, 0);
    }
    flushStats();
    if (SUCCEEDED(hr)) CoUninitialize();
}

void LaunchpadWindow::OnIconReady() {
    std::deque<IconReady> batch;
    {
        std::lock_guard lk(iconMutex_);
        batch.swap(ready_);
    }
    if (!renderer_) return;
    const int pageBegin = page_ * kPerPage;
    const int pageEnd = std::min<int>(pageBegin + kPerPage, static_cast<int>(order_.size()));
    auto onCurrentPage = [&](int appIndex) {
        for (int pos = pageBegin; pos < pageEnd; ++pos) {
            if (order_[static_cast<size_t>(pos)] == appIndex) return true;
        }
        return false;
    };
    bool currentPageChanged = false;
    bool dirtyDuringAnim = false;
    for (IconReady& r : batch) {
        if (r.generation != iconGen_) continue;  // 窗口已关闭/重开，旧结果丢弃
        if (r.sizePx != iconPx_) continue;       // 缩放已变化，旧尺寸结果作废（已按新尺寸重新排队）
        if (r.px.empty()) continue;
        const std::wstring key = AssetIconKey(r.path, r.sizePx);
        AtlasSprite sprite;
        std::vector<std::wstring> evicted;
        if (!atlas_.Insert(*renderer_, key, r.px, &sprite, &evicted)) continue;
        icons_[r.index] = sprite;
        // 预取其它页的图标只更新缓存，不触发当前页重画
        if (onCurrentPage(r.index)) {
            if (animating_) {
                dirtyDuringAnim = true;
            } else {
                currentPageChanged = true;
            }
        }
    }
    if (animating_) {
        if (dirtyDuringAnim) iconsDirty_ = true;  // 动画结束后补画到新页
        return;
    }
    if (!currentPageChanged) return;
    RenderPage(pages_[curSlot_], page_);
    renderer_->Commit();
}

// ---------------------------------------------------------------------------
// 显示 / 隐藏
// ---------------------------------------------------------------------------

void LaunchpadWindow::Show(const RECT* anchor) {
    if (!EnsureWindow()) return;
    // 在鼠标所在显示器（有 Dock 锚点时取 Dock 所在显示器）上以「上拉」方式打开：底边贴近 Dock 上沿
    hasAnchor_ = anchor && anchor->right > anchor->left && anchor->bottom > anchor->top;
    if (hasAnchor_) anchor_ = *anchor;
    POINT cursor{};
    if (!GetCursorPos(&cursor)) cursor = POINT{0, 0};
    const MonitorInfo active = hasAnchor_ ? MonitorForRect(anchor_) : MonitorForPoint(cursor);
    const HMONITOR oldMonitor = monitor_;
    const float oldScale = scale_;
    UpdateScaleFor(active);
    const bool monitorChanged = active.handle != oldMonitor || scale_ != oldScale;
    PlaceWindow();
    if (!EnsureRenderer()) return;
    const UINT ew = static_cast<UINT>(std::lround(kWidth * scale_));
    const UINT eh = static_cast<UINT>(std::lround(kHeight * scale_));
    if (surface_.width() != ew || surface_.height() != eh) {
        if (!RecreateSurface()) return;
    }
    if (!visible_ || monitorChanged) {
        log::Line(L"Launchpad: open on '%ls' (%ux%u, dpi %u, scale %.2f)", active.device.c_str(), ew, eh, dpi_, scale_);
    }
    query_.clear();
    page_ = 0;
    hovered_ = -1;
    ++iconGen_;
    requested_.clear();
    animating_ = false;
    {
        std::lock_guard lk(iconMutex_);
        jobs_.clear();
        ready_.clear();
        prunePending_ = false;
    }
    EnsureApps();
    // 把当前应用清单交给图标线程做缓存清理
    {
        std::lock_guard lk(iconMutex_);
        prunePaths_.clear();
        prunePaths_.reserve(apps_.size());
        for (const AppEntry& a : apps_) prunePaths_.push_back(a.path);
        pruneSizePx_ = iconPx_;
        prunePending_ = true;
    }
    StartWorker();
    if (!visible_) {
        openedFg_ = GetForegroundWindow();
        if (openedFg_ == hwnd_) openedFg_ = nullptr;
        ShowWindow(hwnd_, SW_SHOW);
        visible_ = true;
    }
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);
    // 激活自己：之后点到启动台外面任何地方都会收到 WM_ACTIVATE(WA_INACTIVE) 而关闭；
    // 没抢到前台时由 kTimerFocus 轮询兜底（前台变化 / 在启动台外按下鼠标）。
    activated_ = (GetForegroundWindow() == hwnd_);
    if (!activated_) log::Line(L"Launchpad: SetForegroundWindow failed, fallback to polling");
    SetTimer(hwnd_, kTimerFocus, kFocusPollMs, nullptr);
    ApplyFilter();
    ResetPageView();
    EnsurePageIcons();
}

void LaunchpadWindow::Hide() {
    if (!hwnd_) return;
    const bool wasVisible = visible_;
    // 因 Esc / 关闭按钮收起且自己仍在前台：把焦点还给打开前的窗口（点击外部抢走焦点时不还）
    if (wasVisible && activated_ && openedFg_ && IsWindow(openedFg_) && GetForegroundWindow() == hwnd_) {
        SetForegroundWindow(openedFg_);
    }
    activated_ = false;
    openedFg_ = nullptr;
    KillTimer(hwnd_, kTimerFocus);
    ++iconGen_;
    requested_.clear();
    {
        std::lock_guard lk(iconMutex_);
        jobs_.clear();
        prunePending_ = false;
    }
    ReleaseRenderer();
    visible_ = false;
    ShowWindow(hwnd_, SW_HIDE);
    hovered_ = -1;
    trackingMouse_ = false;
    if (wasVisible) {
        SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
        log::Line(L"Launchpad: hidden");
    }
}

void LaunchpadWindow::PollForeground() {
    if (!visible_ || !hwnd_) return;
    const HWND fg = GetForegroundWindow();
    if (activated_) {
        // 已激活：前台不是自己就说明点到外面 / 焦点被别的窗口拿走 → 关闭
        if (fg != hwnd_) Hide();
        return;
    }
    // 没抢到前台的兜底：前台变化 / 在启动台矩形外按下鼠标
    if (fg && fg != hwnd_ && fg != openedFg_) {
        Hide();
        return;
    }
    if ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000) {
        POINT pt{};
        RECT wr{};
        if (GetCursorPos(&pt) && GetWindowRect(hwnd_, &wr) && !PtInRect(&wr, pt)) Hide();
    }
}

void LaunchpadWindow::Toggle() {
    if (visible_) {
        Hide();
    } else {
        Show();
    }
}

// ---------------------------------------------------------------------------
// 绘制
// ---------------------------------------------------------------------------

void LaunchpadWindow::FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius,
                                const D2D1_COLOR_F& color) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    dc->FillRoundedRectangle(&rr, brush.Get());
}

void LaunchpadWindow::StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius,
                                  const D2D1_COLOR_F& color, float width) {
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, radius, radius);
    dc->DrawRoundedRectangle(&rr, brush.Get(), width);
}

void LaunchpadWindow::Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size,
                            int weight, const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align) {
    IDWriteTextFormat* fmt = text_.Format(size, weight, align, false);
    text_.Draw(dc, text, rect, fmt, color);
}

int LaunchpadWindow::AddChromeHot(const D2D1_RECT_F& rect, int kind, int index) {
    chromeHots_.push_back(Hot{rect, kind, index});
    return static_cast<int>(chromeHots_.size()) - 1;
}

int LaunchpadWindow::HitTest(float lx, float ly) const {
    for (size_t i = 0; i < hots_.size(); ++i) {
        const Hot& h = hots_[i];
        if (lx >= h.rect.left && lx <= h.rect.right && ly >= h.rect.top && ly <= h.rect.bottom) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void LaunchpadWindow::RebuildHots() {
    hots_ = chromeHots_;
    if (order_.empty()) return;
    const int begin = page_ * kPerPage;
    const int end = std::min<int>(begin + kPerPage, static_cast<int>(order_.size()));
    for (int pos = begin; pos < end; ++pos) {
        const int slot = pos - begin;
        hots_.push_back(Hot{TileRect(slot), HotLaunch, order_[static_cast<size_t>(pos)]});
    }
}

void LaunchpadWindow::RenderChrome() {
    if (!renderer_ || !surface_.valid()) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    dc->SetDpi(96.0f * s, 96.0f * s);

    chromeHots_.clear();
    // 面板背景半透明、不画外框线（圆角由 D2D 圆角填充 + DirectComposition 透出底下的壁纸/窗口）
    FillRound(dc, D2D1::RectF(0.5f, 0.5f, kWidth - 0.5f, kHeight - 0.5f), 18.0f,
              Rgba(0.055f, 0.063f, 0.086f, 0.80f));

    const D2D1_COLOR_F text = Rgba(0.92f, 0.94f, 0.98f, 1.0f);
    const D2D1_COLOR_F muted = Rgba(0.60f, 0.65f, 0.75f, 1.0f);
    const D2D1_COLOR_F accent = Rgba(0.30f, 0.54f, 0.98f, 1.0f);

    // 标题
    Label(dc, L"启动台", D2D1::RectF(48.0f, 20.0f, 320.0f, 64.0f), 22.0f, 600, text, DWRITE_TEXT_ALIGNMENT_LEADING);
    Label(dc, std::to_wstring(apps_.size()) + L" 个应用", D2D1::RectF(170.0f, 28.0f, 330.0f, 60.0f), 12.0f, 400,
          muted, DWRITE_TEXT_ALIGNMENT_LEADING);

    // 搜索框
    const D2D1_RECT_F searchBox = D2D1::RectF(330.0f, 22.0f, 900.0f, 64.0f);
    FillRound(dc, searchBox, 12.0f, White(0.06f));
    StrokeRound(dc, searchBox, 12.0f, query_.empty() ? White(0.10f) : Rgba(0.36f, 0.60f, 1.0f, 0.85f), 1.0f);
    if (query_.empty()) {
        Label(dc, L"直接输入文字搜索应用…", D2D1::RectF(350.0f, 22.0f, 880.0f, 64.0f), 15.0f, 400, muted,
              DWRITE_TEXT_ALIGNMENT_LEADING);
    } else {
        Label(dc, query_, D2D1::RectF(350.0f, 22.0f, 880.0f, 64.0f), 15.0f, 500, text, DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // 关闭按钮
    const D2D1_RECT_F close = D2D1::RectF(kWidth - 64.0f, 20.0f, kWidth - 28.0f, 56.0f);
    const int hClose = AddChromeHot(close, HotClose, 0);
    FillRound(dc, close, 8.0f, hClose == hovered_ ? White(0.14f) : White(0.07f));
    Label(dc, L"×", close, 18.0f, 400, White(0.86f), DWRITE_TEXT_ALIGNMENT_CENTER);

    // 空状态提示（磁贴区域由页面表面负责，这里只画文字）
    if (apps_.empty()) {
        Label(dc, L"桌面上没有找到应用快捷方式", D2D1::RectF(0.0f, 320.0f, kWidth, 380.0f), 16.0f, 500, muted,
              DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (order_.empty()) {
        Label(dc, L"没有匹配“" + query_ + L"”的应用", D2D1::RectF(0.0f, 320.0f, kWidth, 380.0f), 16.0f, 500, muted,
              DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // 分页圆点
    const int pages = PageCount();
    if (pages > 1) {
        const float cy = 724.0f;
        const float startX = kWidth * 0.5f - static_cast<float>(pages - 1) * 11.0f;
        for (int i = 0; i < pages; ++i) {
            const float cx = startX + static_cast<float>(i) * 22.0f;
            const D2D1_RECT_F dot = D2D1::RectF(cx - 10.0f, cy - 10.0f, cx + 10.0f, cy + 10.0f);
            const int h = AddChromeHot(dot, HotPage, i);
            const bool active = i == page_;
            ComPtr<ID2D1SolidColorBrush> brush;
            const D2D1_COLOR_F color = active ? accent : (h == hovered_ ? White(0.55f) : White(0.22f));
            if (SUCCEEDED(dc->CreateSolidColorBrush(color, brush.Put()))) {
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 5.0f, 5.0f), brush.Get());
            }
        }
    }

    Label(dc, L"输入文字搜索 · ← → 或滚轮翻页 · 回车启动第一个结果 · Esc 关闭",
          D2D1::RectF(0.0f, 752.0f, kWidth, 778.0f), 12.0f, 400, Rgba(0.45f, 0.50f, 0.60f, 1.0f),
          DWRITE_TEXT_ALIGNMENT_CENTER);

    surface_.EndDraw();
}

bool LaunchpadWindow::RenderPage(Surface& surf, int pageIndex) {
    if (!renderer_ || !surf.valid()) return false;
    if (!surf.BeginDraw()) return false;
    ID2D1DeviceContext* dc = surf.dc();
    const float s = DpiScale();
    dc->SetDpi(96.0f * s, 96.0f * s);

    if (!order_.empty() && pageIndex >= 0) {
        int hoveredApp = -1;
        if (pageIndex == page_ && hovered_ >= 0 && hovered_ < static_cast<int>(hots_.size())) {
            const Hot& hh = hots_[static_cast<size_t>(hovered_)];
            if (hh.kind == HotLaunch) hoveredApp = hh.index;
        }
        const int begin = pageIndex * kPerPage;
        const int end = std::min<int>(begin + kPerPage, static_cast<int>(order_.size()));
        for (int pos = begin; pos < end; ++pos) {
            const int slot = pos - begin;
            const int col = slot % kCols;
            const int row = slot / kCols;
            const float x = kGridX + static_cast<float>(col) * kCellW;
            const float y = kGridY + static_cast<float>(row) * kCellH;
            const int appIndex = order_[static_cast<size_t>(pos)];
            const bool hov = appIndex == hoveredApp;
            const D2D1_RECT_F tile = TileRect(slot);
            if (hov) FillRound(dc, tile, 16.0f, White(0.06f));

            // 图标不再垫圆角底块（与 Dock 图标一致）；悬停只高亮整格
            auto it = icons_.find(appIndex);
            if (it != icons_.end() && atlas_.Alive(it->second)) {
                const float ix = x + (kCellW - kIconArt) * 0.5f;
                const float iy = y + 6.0f + (kIconBox - kIconArt) * 0.5f;
                atlas_.Draw(dc, it->second, D2D1::RectF(ix, iy, ix + kIconArt, iy + kIconArt));
            }
            const std::wstring& name = apps_[static_cast<size_t>(appIndex)].name;
            Label(dc, name, D2D1::RectF(x + 6.0f, y + 106.0f, x + kCellW - 6.0f, y + 130.0f), 12.0f, 400,
                  hov ? White(0.96f) : Rgba(0.82f, 0.86f, 0.93f, 1.0f), DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    }
    return surf.EndDraw();
}

// ---------------------------------------------------------------------------
// 窗口过程
// ---------------------------------------------------------------------------

LRESULT CALLBACK LaunchpadWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    LaunchpadWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<LaunchpadWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<LaunchpadWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT LaunchpadWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
            if (wp == kTimerAnim) {
                OnAnimTick();
                return 0;
            }
            if (wp == kTimerFocus) {
                PollForeground();
                return 0;
            }
            break;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE && visible_) {
                Hide();
                return 0;
            }
            break;
        case kMsgIconReady:
            OnIconReady();
            return 0;
        case WM_MOUSEMOVE: {
            if (!trackingMouse_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                trackingMouse_ = true;
            }
            const float s = DpiScale();
            ApplyHover(HitTest(static_cast<float>(GET_X_LPARAM(lp)) / s, static_cast<float>(GET_Y_LPARAM(lp)) / s));
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            ApplyHover(-1);
            return 0;
        case WM_LBUTTONUP: {
            if (animating_) return 0;  // 翻页过渡期间不接受点击
            const float s = DpiScale();
            const int idx = HitTest(static_cast<float>(GET_X_LPARAM(lp)) / s, static_cast<float>(GET_Y_LPARAM(lp)) / s);
            if (idx >= 0 && idx < static_cast<int>(hots_.size())) {
                const Hot hot = hots_[static_cast<size_t>(idx)];
                hovered_ = -1;
                if (hot.kind == HotLaunch) {
                    Launch(hot.index);
                } else if (hot.kind == HotPage) {
                    SetPage(hot.index);
                } else if (hot.kind == HotClose) {
                    Hide();
                }
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            const short delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta > 0) {
                SetPage(page_ - 1);
            } else if (delta < 0) {
                SetPage(page_ + 1);
            }
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && hovered_ >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_KEYDOWN:
            if (wp == VK_ESCAPE) {
                if (!query_.empty()) {
                    query_.clear();
                    page_ = 0;
                    hovered_ = -1;
                    ApplyFilter();
                    EnsurePageIcons();
                    ResetPageView();
                } else {
                    Hide();
                }
                return 0;
            }
            if (wp == VK_LEFT) {
                SetPage(page_ - 1);
                return 0;
            }
            if (wp == VK_RIGHT) {
                SetPage(page_ + 1);
                return 0;
            }
            if (wp == VK_BACK) {
                HandleQueryBackspace();
                return 0;
            }
            if (wp == VK_RETURN) {
                if (!order_.empty()) Launch(order_.front());
                return 0;
            }
            if (wp == VK_NEXT) {
                SetPage(page_ + 1);
                return 0;
            }
            if (wp == VK_PRIOR) {
                SetPage(page_ - 1);
                return 0;
            }
            break;
        case WM_CHAR:
            HandleQueryChar(static_cast<wchar_t>(wp));
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_ACTIVATE;
        case WM_DPICHANGED:
            ApplyDpiChange(HIWORD(wp) ? HIWORD(wp) : LOWORD(wp), reinterpret_cast<const RECT*>(lp));
            return 0;
        case WM_DISPLAYCHANGE:
            HandleDisplayChange();
            return 0;
        case WM_CLOSE:
            Hide();
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
