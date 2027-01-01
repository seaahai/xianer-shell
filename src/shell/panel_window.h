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

// 设置面板对外动作：面板只读模型，所有修改通过回调交给 App；App 改完后调用 Refresh()。
struct PanelActions {
    std::function<void(bool visible)> setDockVisible;
    std::function<void(bool hide)> setHideTaskbar;
    std::function<void(std::vector<DockItem> items)> setDockItems;
    std::function<void()> addDockApp;
    std::function<void(WallpaperFit fit)> setWallpaperFit;
    std::function<void()> pickLocalWallpaper;
    std::function<void(const std::wstring& cachePath, const std::wstring& title)> applyOnlineWallpaper;
    std::function<void()> accountChanged;  // 账号信息（settings.account）变化后由 App 落盘
};

// 设置 / 在线壁纸面板：一个 WS_POPUP + DirectComposition 的窗口，D2D 绘制 + DirectWrite 文本。
// 打开时才创建渲染器与表面，关闭时全部释放（静止不占资源）；只有输入或数据变化才重绘。
// 在线壁纸的 HTTP、缩略图解码、原图下载都在面板内的后台线程完成，结果 PostMessage 回 UI 线程。
class PanelWindow {
public:
    PanelWindow(HINSTANCE hinst, Settings* model, PanelActions actions);
    ~PanelWindow();

    PanelWindow(const PanelWindow&) = delete;
    PanelWindow& operator=(const PanelWindow&) = delete;

    void ShowSettings();
    void ShowLibrary();
    void Refresh();
    void Hide();
    bool visible() const noexcept { return visible_; }

private:
    enum class View { Settings, Library };
    enum Action : int {
        ActNone = 0,
        ActClose,
        ActToggleDock,
        ActToggleHideTaskbar,
        ActRemoveItem,
        ActAddItem,
        ActPickLocal,
        ActSetFit,
        ActOpenLibrary,
        ActBackSettings,
        ActSetSort,
        ActPrevPage,
        ActNextPage,
        ActReload,
        ActPickCard,
        ActLogin,
        ActCancelLogin,
        ActLogout,
    };

    enum class JobKind { FetchPage, FetchThumb, DownloadFull, StartLogin, PollLogin, FetchMe, RevokeLogin };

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
        std::wstring title;
        std::wstring deviceCode;
        std::wstring token;
    };

    struct WorkerResult {
        JobKind kind = JobKind::FetchPage;
        int gen = 0;
        int index = 0;
        long long id = 0;
        std::wstring title;
        std::wstring error;
        LibraryPage page;
        IconPixels image;
        std::wstring path;
        int loginGen = 0;
        DeviceLogin login;
        DevicePollStatus pollStatus = DevicePollStatus::Error;
        std::wstring token;
        AccountInfo account;
        bool invalidToken = false;
    };

    struct ThumbEntry {
        AtlasSprite sprite;
        ULONGLONG lastUse = 0;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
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

    // 绘制
    void Render();
    void RenderHeader(ID2D1DeviceContext* dc, const std::wstring& title, const std::wstring& suffix);
    void RenderCloseButton(ID2D1DeviceContext* dc);
    void RenderSettings(ID2D1DeviceContext* dc);
    void RenderAccountBar(ID2D1DeviceContext* dc, float y);
    void RenderLibrary(ID2D1DeviceContext* dc);
    void FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color,
                     float width);
    void Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size, int weight,
               const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align, bool wrap = false);

    int AddHot(const D2D1_RECT_F& rect, int action, int param, bool enabled);
    // 返回命中 hot 在 hots_ 中的下标；未命中返回 -1
    int HitTest(float lx, float ly, Hot& out) const;
    void Execute(int action, int param);

    // 在线壁纸库
    std::vector<DockItem> ResolvedItems() const;
    void LoadPage(int page);
    void PickCard(int index);
    void StartWorker();
    void SuspendWorker();
    void StopWorker();
    void PushJob(WorkerJob job);
    void WorkerMain();
    void OnWorkerResults();
    WorkerResult FetchPageJob(const WorkerJob& job) const;
    WorkerResult FetchThumbJob(const WorkerJob& job) const;
    WorkerResult DownloadJob(const WorkerJob& job) const;
    // 把缩略图像素插入图集并记入缩略图 LRU（超出条数时移除最久未用的一项）
    bool InsertThumb(long long id, const IconPixels& px);
    // 确保第 index 张卡片的缩略图精灵可绘制：失效时先试内存缓存，未命中则重新排队让工作线程取
    bool EnsureCardSprite(size_t index);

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
    float scale_ = 1.0f;          // 实际界面缩放（按工作区适配后的值）
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;
    TextRenderer text_;
    bool visible_ = false;
    View view_ = View::Settings;

    std::vector<Hot> hots_;
    int hovered_ = -1;
    bool trackingMouse_ = false;

    // 在线壁纸状态
    int sortIndex_ = 0;
    LibraryPage page_;
    bool pageLoading_ = false;
    std::wstring libraryError_;
    int requestedPage_ = 1;
    int pageGen_ = 0;
    std::vector<AtlasSprite> cardSprites_;  // 当前页每张卡片的图集精灵
    BitmapAtlas atlas_{2048, 2, 1};         // 缩略图图集（2048² 页，最多 2 页，1px 透明边框）
    std::unordered_set<long long> thumbPending_;  // 已排队等缩略图的壁纸 id
    ComPtr<ID2D1RoundedRectangleGeometry> cardClip_;
    int downloadingIndex_ = -1;
    long long downloadingId_ = 0;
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
