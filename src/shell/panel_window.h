#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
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
#include "platform/image_decode.h"
#include "platform/monitor.h"
#include "services/account.h"
#include "services/online_library.h"
#include "services/settings.h"
#include "services/wallpaper.h"

namespace xs {

// 面板对外动作：面板只读模型，所有修改通过回调交给 App；App 改完后调用 Refresh()。
struct PanelActions {
    std::function<void(bool visible)> setDockVisible;
    std::function<void(bool hide)> setHideTaskbar;
    std::function<void(bool floating)> setDockFloating;  // Dock 浮动显示（不占屏幕空间）
    std::function<void(bool autoHide)> setTaskbarHideMode;  // 隐藏任务栏方式：true 自动隐藏 / false 完全隐藏
    std::function<void(int mode)> setDesktopIcons;        // 桌面图标：0 显示（关闭） / 1 双击隐藏 / 2 完全隐藏
    std::function<void(bool visible)> setDockTrayVisible;
    std::function<void(bool visible)> setIslandVisible;
    std::function<void(bool visible)> setSpectrumWidget;  // 桌面组件：音频频谱
    std::function<void(const SpectrumWidgetSettings& style)> setSpectrumWidgetStyle;  // 频谱组件背景/位置/尺寸
    std::function<void(const SurfaceSettings& style)> setDockSurface;
    std::function<void(const SurfaceSettings& style)> setIslandSurface;
    std::function<void(std::vector<DockItem> items)> setDockItems;
    std::function<void(WallpaperFit fit)> setWallpaperFit;
    std::function<void()> pickLocalWallpaper;  // 导入图片到本地壁纸库（可多选）
    std::function<void(const std::wstring& path)> applyLocalWallpaper;
    std::function<void(const std::wstring& path)> removeLocalWallpaper;
    std::function<void(bool enabled, int minutes)> setLocalRotate;
    std::function<void(const std::wstring& cachePath, const std::wstring& title)> applyOnlineWallpaper;
    std::function<void(const std::wstring& cachePath, const std::wstring& title)> importOnlineWallpaper;  // 在线壁纸「导入到本地」：复制进本地壁纸库
    std::function<void()> accountChanged;  // 账号信息（settings.account）变化后由 App 落盘
};

// xianer.vip 桌面端面板：WS_OVERLAPPEDWINDOW（无边框）+ DirectComposition 窗口，D2D 绘制 + DirectWrite 文本。
// 四个视图：首页（默认，全屏轮播，12 张由网站后台「桌面端轮播」配置）/ 在线壁纸（网站同款 4 列卡片网格 + 搜索）
// / 本地壁纸（当前壁纸预览与填充方式）/ 桌面美化（全部设置项）。
// 顶部是透明胶囊导航（叠在内容上），右侧搜索胶囊与登录入口，配色沿用 xianer.vip 暗色主题。
// 打开时才创建渲染器与表面，关闭时全部释放（静止不占资源）；只有输入或数据变化才重绘。
// 在线壁纸的 HTTP、缩略图解码、原图下载都在面板内的后台线程完成，结果 PostMessage 回 UI 线程。
class PanelWindow {
public:
    PanelWindow(HINSTANCE hinst, Settings* model, PanelActions actions);
    ~PanelWindow();

    PanelWindow(const PanelWindow&) = delete;
    PanelWindow& operator=(const PanelWindow&) = delete;

    void ShowSettings();  // 打开面板（首页轮播，托盘/Dock 菜单入口）
    void ShowLibrary();   // 打开「在线壁纸」视图（网站同款网格）
    void Refresh();
    void Hide();
    bool visible() const noexcept { return visible_; }

private:
    enum class View { Home, Online, Local, Beautify };
    enum Action : int {
        ActNone = 0,
        ActClose,
        ActMinimize,
        ActToggleMax,
        ActNavHome,
        ActNavOnline,
        ActNavLocal,
        ActNavBeautify,
        ActSearchSubmit,
        ActSearchClear,
        ActTopLogin,      // 顶栏登录入口：未登录发起登录 / 等待时取消 / 已登录跳到桌面美化
        ActPrevPage,
        ActNextPage,
        ActReload,
        ActPickCard,      // 在线壁纸卡片：打开壁纸详情弹层
        ActDetailClose,   // 详情弹层：关闭
        ActApplyDetail,   // 详情弹层：设为壁纸
        ActDownloadDetail,// 详情弹层：打开网站 4K 原图下载链接（消耗网站每日次数）
        ActImportDetail,  // 详情弹层：导入到本地壁纸库（消耗每日导入次数，普通 3 / 会员 30）
        ActApplyHero,     // 轮播大图上的「设为壁纸」
        ActHeroPrev,
        ActHeroNext,
        ActHeroDot,
        ActPickLocal,       // 本地壁纸：导入图片
        ActApplyLocal,      // 本地壁纸卡片：设为壁纸（param = localList 下标）
        ActRemoveLocal,     // 本地壁纸卡片右上角 ×：从壁纸库移除（param = localList 下标）
        ActToggleRotate,    // 本地壁纸轮播开关
        ActSetRotateMinutes,// 本地壁纸轮播间隔（param = 分钟）
        ActLocalPagePrev,   // 本地壁纸列表上一页
        ActLocalPageNext,   // 本地壁纸列表下一页
        ActSetFit,
        ActBeautifyTab,   // 桌面美化：切换卡片（param = 卡片下标：0 Dock / 1 灵动岛 / 2 任务栏 / 3 桌面图标 / 4 桌面组件 / 5 系统设置）
        ActToggleDock,
        ActToggleDockFloating,  // Dock 浮动显示开关
        ActToggleHideTaskbar,
        ActSetTaskbarHideMode,  // param 0 = 自动隐藏 / 1 = 完全隐藏
        ActSetDesktopIcons,     // param 1 = 双击隐藏 / 2 = 完全隐藏（开关关闭即显示，不再单独提供「显示」档）
        ActToggleDesktopIcons,  // 桌面图标卡片右侧内联开关：隐藏图标（显示 <-> 隐藏）
        ActToggleDockTray,
        ActToggleIsland,
        ActToggleSpectrumWidget,  // 桌面组件：音频频谱开关
        ActSpectrumScaleStep,     // 频谱组件尺寸：param 0 = 缩小 / 1 = 放大
        ActSpectrumScaleReset,    // 频谱组件尺寸归 100%
        ActOpacitySlider,      // param = item（0 Dock / 1 灵动岛 / 2 音频频谱）：拖动/点击透明度滑杆 0..100
        ActSurfaceStep,        // param = item*100 + axis*10 + 方向（0 = −step / 1 = +step）
        ActSurfaceReset,       // param = item：位置归零
        ActToggleAutoStart,
        ActLogout,
    };

    enum class JobKind { FetchPage, FetchThumb, DownloadFull, FetchHero, FetchLocalThumb, ImportWallpaper, StartLogin, PollLogin, FetchMe, RevokeLogin };

    struct Hot {
        D2D1_RECT_F rect{};
        int action = ActNone;
        int param = 0;
        bool enabled = true;
    };

    struct WorkerJob {
        JobKind kind = JobKind::FetchPage;
        int gen = 0;
        int index = 0;
        long long id = 0;
        std::wstring url;
        std::wstring path;  // FetchLocalThumb：本地壁纸文件路径
        std::wstring title;
        std::wstring deviceCode;
        std::wstring token;
        bool useImportApi = false;  // ImportWallpaper：先 POST /wallpapers/import 扣次数取原图地址
    };

    struct WorkerResult {
        JobKind kind = JobKind::FetchPage;
        int gen = 0;
        int index = 0;
        long long id = 0;
        std::wstring title;
        std::wstring error;
        std::wstring path;  // DownloadFull/FetchHero：缓存文件；FetchLocalThumb：本地壁纸文件路径
        LibraryPage page;
        IconPixels image;
        int loginGen = 0;
        DeviceLogin login;
        DevicePollStatus pollStatus = DevicePollStatus::Error;
        std::wstring token;
        AccountInfo account;
        bool invalidToken = false;
        int importLeft = -1;   // ImportWallpaper：接口返回的今日剩余导入次数（-1 = 未提供）
        int importLimit = 0;
    };

    struct ThumbEntry {
        AtlasSprite sprite;
        ULONGLONG lastUse = 0;
    };

    // 大图精灵（轮播原图 / 本地壁纸预览）：与缩略图共用一块 2048² 图集，LRU 上限更小。
    struct BigEntry {
        AtlasSprite sprite;
        ULONGLONG lastUse = 0;
    };

    // 当前窗口尺寸下的搜索结果网格布局（逻辑坐标，96 DPI 空间；仅搜索模式使用）。
    struct GridMetrics {
        float gx = 24.0f;
        float gy = 0.0f;
        float cw = 176.0f;
        float ch = 132.0f;
        float gapX = 24.0f;
        float gapY = 20.0f;
        int cols = 4;
        int rows = 2;
        int capacity() const noexcept { return cols * rows; }
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK EditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureWindow();
    bool EnsureRenderer();
    bool RecreateSurface();
    void ReleaseRenderer();
    void UpdateScaleFor(const MonitorInfo& m);
    RECT WorkArea() const;
    void PlaceWindow();
    void ShowView(View view);
    void ApplyDpiChange(UINT newDpi, const RECT* suggested);
    void HandleDisplayChange();
    float DpiScale() const;
    // 窗口逻辑尺寸（96 DPI 空间）：适中窗口（不超过 1240x780），随显示器缩放
    GridMetrics ComputeGrid() const;
    // 当前视图一页取多少条：首页固定 12（轮播位），在线壁纸 = 网格容量
    int DesiredPageCapacity() const;
    // 顶层控件随窗口尺寸/DPI 摆放：搜索输入框等子窗口的物理位置
    void LayoutChrome();
    // 搜索输入框字体按 DPI 重建（仅 DPI 变化时）
    void EnsureEditFont();

    // 绘制
    void Render();
    void RenderTopBar(ID2D1DeviceContext* dc);
    void RenderHome(ID2D1DeviceContext* dc);
    void RenderOnline(ID2D1DeviceContext* dc);
    void RenderDetail(ID2D1DeviceContext* dc);
    void RenderHero(ID2D1DeviceContext* dc);
    void RenderLocal(ID2D1DeviceContext* dc);
    void RenderBeautify(ID2D1DeviceContext* dc);
    void RenderBeautifyDetail(ID2D1DeviceContext* dc, float x0, float x1);
    void RenderAccountBar(ID2D1DeviceContext* dc, float x0, float x1, float y);
    void RenderToggle(ID2D1DeviceContext* dc, const D2D1_RECT_F& row, const std::wstring& title, bool on, int action);
    void FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color,
                     float width);
    void Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size, int weight,
               const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align, bool wrap = false);
    // 把精灵按 cover（填满裁切）画进目标矩形；需要圆角时传入已建的几何
    void DrawSpriteCover(ID2D1DeviceContext* dc, const AtlasSprite& sp, const D2D1_RECT_F& dst);

    int AddHot(const D2D1_RECT_F& rect, int action, int param, bool enabled);
    // 返回命中 hot 在 hots_ 中的下标；未命中返回 -1
    int HitTest(float lx, float ly, Hot& out) const;
    void Execute(int action, int param);
    // 透明度滑杆：按鼠标逻辑 x 换算 0..100 并实时应用（拖动过程持续调用）
    void ApplyOpacitySlider(int item, float lx);
    // 桌面元素（0 Dock / 1 灵动岛 / 2 音频频谱）的外观设置读写
    SurfaceSettings GetSurfaceStyle(int item) const;
    void ApplySurfaceStyle(int item, const SurfaceSettings& st);

    // 在线壁纸库
    void LoadPage(int page);
    void PushPageJob(int page, bool home, int capacity);
    // 首页 / 在线壁纸各留一份列表缓存：离开该视图时记下，切回来先还原再后台静默刷新（避免闪屏）
    void CacheCurrentList();
    void RebuildCardSpritesFromThumbs();
    std::wstring OnlineListIdentity() const;
    std::wstring OnlineListKey(int page, int capacity) const;
    void PickCard(int index);       // 点击在线壁纸卡片 = 打开详情弹层
    void CloseDetail();
    void ApplyDetail();
    void DownloadDetail();
    void ImportDetail();
    void SubmitSearch();
    void ClearSearch();
    void ApplyHero();
    void AdvanceHero();
    void UpdateHeroTimer();
    void StartWorker();
    void SuspendWorker();
    void StopWorker();
    void PushJob(WorkerJob job);
    void WorkerMain();
    void OnWorkerResults();
    WorkerResult FetchPageJob(const WorkerJob& job) const;
    WorkerResult FetchThumbJob(const WorkerJob& job) const;
    // 原图下载到 cache\wallpapers\online_<id>.<ext>（已存在则直接返回路径）
    WorkerResult DownloadJob(const WorkerJob& job) const;
    // 轮播大图：下载原图（与 DownloadJob 同一缓存文件）并解码为 ≤1600 边的像素
    WorkerResult FetchHeroJob(const WorkerJob& job) const;
    // 本地壁纸库卡片缩略图：读文件解码为 ≤kThumbEdge 像素（工作线程执行）
    WorkerResult FetchLocalThumbJob(const WorkerJob& job) const;
    // 在线壁纸「导入到本地」：先调网站接口扣次数拿原图地址，再下载到壁纸缓存（工作线程执行）
    WorkerResult ImportJob(const WorkerJob& job) const;
    // 把缩略图像素插入图集并记入缩略图 LRU（超出条数时移除最久未用的一项）
    bool InsertThumb(long long id, const IconPixels& px);
    // 确保第 index 张卡片的缩略图精灵可绘制：失效时先试内存缓存，未命中则重新排队让工作线程取
    bool EnsureCardSprite(size_t index);
    // 大图（轮播原图/详情大图）入图集 + LRU（上限 4 条）
    bool InsertBig(const std::wstring& key, const IconPixels& px);
    // 本地壁纸库：卡片缩略图（键 "localthumb:<小写路径>"，按路径 LRU）——确保精灵可绘制，失效时重新排队解码
    bool EnsureLocalSprite(const std::wstring& path);
    bool InsertLocalThumb(const std::wstring& key, const IconPixels& px);

    // 账号（设备码登录）
    enum class LoginStage { Idle, Requesting, Waiting };
    void StartLoginFlow();
    void CancelLoginFlow(bool rememberNotice);
    void SubmitLogout();
    void RequestMeIfStale(bool force);
    void OnLoginTimer();
    bool HandleLoginResult(const WorkerResult& r);

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    Settings* model_ = nullptr;
    PanelActions actions_;

    HMONITOR monitor_ = nullptr;  // 面板当前所在显示器
    UINT dpi_ = 96;               // 该显示器的有效 DPI
    float scale_ = 1.0f;          // 物理像素 / 逻辑坐标（dpi / 96）
    float uiW_ = 1024.0f;         // 窗口逻辑宽（96 DPI 空间）
    float uiH_ = 680.0f;          // 窗口逻辑高
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;
    TextRenderer text_;
    bool visible_ = false;
    View view_ = View::Home;
    int beautifyTab_ = 0;  // 桌面美化：当前切到的卡片（0 Dock / 1 灵动岛 / 2 任务栏 / 3 桌面图标 / 4 桌面组件 / 5 系统设置）

    std::vector<Hot> hots_;
    int hovered_ = -1;
    bool trackingMouse_ = false;
    // 透明度滑杆拖动：正在拖的项（-1 未拖）与上次渲染记录的轨道逻辑矩形
    int sliderDragItem_ = -1;
    D2D1_RECT_F sliderTrack_[3]{};
    bool sliderTrackValid_[3] = {false, false, false};
    bool userSized_ = false;      // 用户手动调整过尺寸/最大化：重开面板不再重置为默认尺寸
    int lastClientW_ = 0;
    int lastClientH_ = 0;

    // 搜索（顶栏右侧胶囊里的 EDIT 子窗口）
    HWND edit_ = nullptr;
    WNDPROC editOrigProc_ = nullptr;  // EDIT 原子类窗口过程（用于拦截回车提交 / Esc 关闭）
    HBRUSH editBrush_ = nullptr;
    HFONT editFont_ = nullptr;
    UINT editFontDpi_ = 0;
    D2D1_RECT_F editRect_{};       // 逻辑位置（上次摆放时的值）
    bool editPlaced_ = false;
    int editPlacedX_ = 0;
    int editPlacedY_ = 0;
    bool searchActive_ = false;
    std::wstring searchQuery_;

    // 在线壁纸状态
    int sortIndex_ = 0;
    LibraryPage page_;
    int pageCapacity_ = 0;        // 当前页请求时的每页条数（随窗口尺寸/视图变化，变了就重取）
    int dataMode_ = 0;            // 当前 page_ 属于哪份列表：0 未加载 / 1 首页轮播（featured）/ 2 在线壁纸网格
    bool pageLoading_ = false;
    // 首页 / 在线壁纸各自的列表缓存：切换导航时先还原上次那一份，避免用另一份数据画一帧再替换（闪屏）
    LibraryPage homePage_;
    bool homeCached_ = false;
    int homeHeroIndex_ = 0;       // 离开首页时的轮播位，切回来保持不跳回第一张
    LibraryPage onlinePage_;
    std::wstring onlineKey_;      // onlinePage_ 对应的请求键（搜索/排序/页码/容量）
    std::wstring pageKey_;        // 当前 page_ 对应的请求键（首页固定 "home"）
    std::wstring listIdentity_;   // 当前列表身份：首页 "home" / 在线壁纸的 搜索+排序
    std::wstring libraryError_;
    int requestedPage_ = 1;
    int pageGen_ = 0;
    std::vector<AtlasSprite> cardSprites_;  // 当前页每张卡片的图集精灵
    BitmapAtlas atlas_{2048, 2, 1};         // 缩略图图集（2048² 页，最多 2 页，1px 透明边框）
    BitmapAtlas bigAtlas_{2048, 2, 1};      // 轮播原图 / 本地预览图集
    std::unordered_map<std::wstring, BigEntry> bigs_;
    std::unordered_set<long long> thumbPending_;  // 已排队等缩略图的壁纸 id
    std::unordered_set<long long> heroPending_;   // 已排队等轮播原图的壁纸 id
    std::unordered_map<long long, std::wstring> heroPaths_;  // 壁纸 id → 已下载的原图缓存路径
    int heroIndex_ = 0;                            // 当前轮播位（指向 page_.items 下标）
    // 本地壁纸库列表
    std::unordered_map<std::wstring, ThumbEntry> localThumbs_;  // 键 "localthumb:" + 小写路径
    std::unordered_set<std::wstring> localPending_;             // 已排队等缩略图的本地文件（小写路径）
    std::unordered_set<std::wstring> localFailed_;              // 解码失败的文件（不再反复重试）
    int localPage_ = 0;                                         // 本地壁纸列表当前页
    ComPtr<ID2D1RoundedRectangleGeometry> cardClip_;
    float cardClipW_ = 0.0f;
    float cardClipH_ = 0.0f;
    ComPtr<ID2D1RoundedRectangleGeometry> heroClip_;
    float heroClipW_ = 0.0f;
    float heroClipH_ = 0.0f;
    int downloadingIndex_ = -1;
    long long downloadingId_ = 0;

    // 在线壁纸详情弹层（点卡片打开）：大图预览 + 设为壁纸 / 导入到本地 / 下载 4K 原图
    bool detailOpen_ = false;
    int detailIndex_ = -1;
    long long detailId_ = 0;
    std::wstring detailTitle_;
    std::wstring detailFullUrl_;
    int detailW_ = 0;
    int detailH_ = 0;
    std::wstring detailDl4k_;       // 该壁纸的网站 4K 原图下载链接（空 = 未配置）
    int detailBusy_ = 0;           // 0 空闲 / 1 正在设为壁纸 / 2 正在导入到本地
    std::wstring detailNotice_;     // 弹层底部状态文字
    bool detailNoticeErr_ = false;
    std::wstring statusText_;
    bool statusError_ = false;
    std::unordered_map<long long, ThumbEntry> thumbs_;
    ULONGLONG useClock_ = 0;

    // 账号状态
    LoginStage loginStage_ = LoginStage::Idle;
    DeviceLogin deviceLogin_;
    long long loginDeadline_ = 0;
    int loginGen_ = 0;
    bool loginPollInFlight_ = false;
    bool meInFlight_ = false;
    std::wstring accountNotice_;
    bool accountNoticeError_ = false;

    // 后台线程
    std::thread workerThread_;
    std::mutex workerMutex_;
    std::condition_variable workerCv_;
    bool workerStop_ = true;
    std::deque<WorkerJob> jobs_;
    std::deque<WorkerResult> results_;
};

}  // namespace xs
