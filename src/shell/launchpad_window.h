#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/atlas.h"
#include "core/renderer.h"
#include "core/surface.h"
#include "core/text.h"
#include "platform/monitor.h"
#include "platform/shell_icon.h"
#include "services/app_index.h"
#include "services/asset_cache.h"

namespace xs {

// 翻页缓动（三次缓出）：t ∈ [0,1] → [0,1]。
inline float LaunchpadEaseOutCubic(float t) {
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    const float u = 1.0f - t;
    return 1.0f - u * u * u;
}

// 翻页位移（逻辑像素）：dir=+1 下一页（新页从右滑入、旧页向左滑出），dir=-1 上一页。
// eased=0 时旧页在 0、新页在 dir*pageWidth；两页始终相邻（toX - fromX == dir*pageWidth）。
inline void LaunchpadSlideOffsets(float eased, int dir, float pageWidth, float* fromX, float* toX) {
    const float d = static_cast<float>(dir);
    if (fromX) *fromX = -d * eased * pageWidth;
    if (toX) *toX = d * (1.0f - eased) * pageWidth;
}

// 启动台：居中弹出的全屏级应用网格（1240×800 逻辑像素），DirectComposition 绘制。
// - 应用列表只来自桌面快捷方式（用户桌面 + 公共桌面的顶层 .lnk/.url，services/app_index），按名称排序、同名去重
// - 7×4 网格分页；直接打字搜索（不区分大小写的子串匹配），左右键/滚轮/圆点翻页，回车启动第一个结果
// - 渲染拆成「外框表面」（背景/标题/搜索框/圆点/页脚，悬停外框控件才重画）+ 两块整窗大小的
//   「页面表面」（只画磁贴）。翻页时旧页与新页各自渲染一次，随后只用 SetOffset + Commit 做
//   合成器位移动画（220 ms 三次缓出），动画期间不重新光栅化
// - 图标在独立 STA 线程用 IShellItemImageFactory 提取，结果 PostMessage 回 UI 线程；
//   像素缓存在进程内（按路径 + 源文件指纹），并落盘到
//   %LOCALAPPDATA%\XianerShell\cache\launchpad\icons\<key>.bin，下次启动直接命中磁盘缓存
// - 打开时才建渲染器/表面，关闭即释放并归还工作集；静止不重绘
class LaunchpadWindow {
public:
    static constexpr ULONGLONG kPageAnimMs = 220;
    // 图标位图边长（物理像素）随当前缩放换算：round(64 * scale)，在 150% 下是 96 px，
    // 与屏幕上 64 逻辑 px 的显示尺寸 1:1，不再把 72px 位图放大导致发糊/锯齿。

    explicit LaunchpadWindow(HINSTANCE hinst);
    ~LaunchpadWindow();

    LaunchpadWindow(const LaunchpadWindow&) = delete;
    LaunchpadWindow& operator=(const LaunchpadWindow&) = delete;

    void Show(const RECT* anchor = nullptr);
    void Hide();
    void Toggle();
    bool visible() const noexcept { return visible_; }

private:
    enum HotKind { HotNone = 0, HotLaunch, HotPage, HotClose };

    struct Hot {
        D2D1_RECT_F rect{};
        int kind = HotNone;
        int index = 0;
    };

    struct IconJob {
        int generation = 0;
        int index = 0;
        int sizePx = 0;  // 请求的图标位图边长（物理像素，随缩放变化）
        std::wstring path;
    };

    struct IconReady {
        int generation = 0;
        int index = 0;
        int sizePx = 0;
        std::wstring path;
        IconPixels px;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureWindow();
    bool EnsureRenderer();
    bool RecreateSurface();
    void ReleaseRenderer();
    void UpdateScaleFor(const MonitorInfo& m);
    void UpdateIconPixels();
    RECT WorkArea() const;
    RECT PlacementRect(const RECT& work) const;
    void PlaceWindow();
    void ApplyDpiChange(UINT newDpi, const RECT* suggested);
    void HandleDisplayChange();
    float DpiScale() const;

    void EnsureApps();
    void ApplyFilter();
    int PageCount() const;
    void SetPage(int page);
    void EnsurePageIcons();
    void HandleQueryChar(wchar_t ch);
    void HandleQueryBackspace();
    void PollForeground();
    void ResetPageView();
    void StartPageSlide(int dir);
    void OnAnimTick();
    void FinishPageSlide();
    void ApplyPageOffsets(float fromXLogical, float toXLogical);
    void ApplyHover(int found);
    void Launch(int itemIndex);
    void StartWorker();
    void StopWorker();
    void WorkerMain();
    void OnIconReady();

    void RenderChrome();
    bool RenderPage(Surface& surface, int pageIndex);
    void RebuildHots();

    void FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color,
                     float width);
    void Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size, int weight,
               const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align);
    int AddChromeHot(const D2D1_RECT_F& rect, int kind, int index);
    int HitTest(float lx, float ly) const;

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    HMONITOR monitor_ = nullptr;  // 当前所在显示器
    UINT dpi_ = 96;               // 该显示器的有效 DPI
    float scale_ = 1.0f;          // 实际界面缩放（按工作区适配后的值）
    RECT anchor_{};               // 上拉锚点（Dock 条带矩形；空 = 贴工作区底边）
    bool hasAnchor_ = false;
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;        // 外框：背景、标题、搜索框、关闭按钮、分页圆点、页脚
    Surface pages_[2];       // 页面磁贴：静止时 curSlot_ 在 (0,0)，另一块停在右侧屏外
    int curSlot_ = 0;        // 静止时持有当前页；动画中为即将滑出的旧页
    bool animating_ = false;
    int animDir_ = 0;        // +1 下一页（新页从右滑入），-1 上一页
    ULONGLONG animStartMs_ = 0;
    bool iconsDirty_ = false;  // 动画期间到位的图标需要在动画结束后补画当前页
    TextRenderer text_;
    bool visible_ = false;
    HWND openedFg_ = nullptr;  // 打开启动台前的前台窗口（Esc/关闭按钮收起时还焦点；点击外部时不还）
    bool activated_ = false;   // 打开时是否成功抢到前台（决定靠 WM_ACTIVATE 还是轮询兜底）

    std::vector<AppEntry> apps_;
    ULONGLONG appsScannedAt_ = 0;
    std::vector<int> order_;  // 过滤后的 app 下标
    std::wstring query_;
    int page_ = 0;

    std::vector<Hot> hots_;        // chromeHots_ 在前，当前页磁贴在后
    std::vector<Hot> chromeHots_;  // 关闭按钮 + 分页圆点
    int hovered_ = -1;
    bool trackingMouse_ = false;

    int iconPx_ = 96;          // 当前缩放下的图标提取/显示边长（物理像素）
    std::unordered_map<int, AtlasSprite> icons_;  // 图标图集里的精灵
    BitmapAtlas atlas_{1024, 2, 1};               // 图标/缩略图通用纹理图集
    std::unordered_set<int> requested_;
    int iconGen_ = 0;

    // 图标线程（进程内常驻，第一次打开启动台时启动）
    std::thread workerThread_;
    std::mutex iconMutex_;
    std::condition_variable iconCv_;
    bool workerStop_ = true;
    bool prunePending_ = false;
    std::vector<std::wstring> prunePaths_;
    int pruneSizePx_ = 0;  // 清理缓存时对应的图标尺寸目录
    std::deque<IconJob> jobs_;
    std::deque<IconReady> ready_;
};

}  // namespace xs
