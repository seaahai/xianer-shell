#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/renderer.h"
#include "core/surface.h"
#include "core/text.h"
#include "platform/shell_icon.h"
#include "services/app_index.h"

namespace xs {

// 启动台：居中弹出的全屏级应用网格（1240×800 逻辑像素），DirectComposition 绘制。
// - 应用列表来自开始菜单快捷方式（services/app_index），按名称排序、同名去重
// - 7×4 网格分页；直接打字搜索（不区分大小写的子串匹配），左右键/滚轮/圆点翻页，回车启动第一个结果
// - 图标在独立 STA 线程用 IShellItemImageFactory 提取，结果 PostMessage 回 UI 线程；
//   像素缓存在进程内（按路径），关掉再开不用重新提取
// - 打开时才建渲染器/表面，关闭即释放并归还工作集；静止不重绘
class LaunchpadWindow {
public:
    explicit LaunchpadWindow(HINSTANCE hinst);
    ~LaunchpadWindow();

    LaunchpadWindow(const LaunchpadWindow&) = delete;
    LaunchpadWindow& operator=(const LaunchpadWindow&) = delete;

    void Show();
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
        std::wstring path;
    };

    struct IconReady {
        int generation = 0;
        int index = 0;
        std::wstring path;
        IconPixels px;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureWindow();
    bool EnsureRenderer();
    bool RecreateSurface();
    void ReleaseRenderer();
    void PlaceWindow();
    float DpiScale() const;

    void EnsureApps();
    void ApplyFilter();
    int PageCount() const;
    void SetPage(int page);
    void EnsurePageIcons();
    void HandleQueryChar(wchar_t ch);
    void HandleQueryBackspace();
    void Launch(int itemIndex);
    void StartWorker();
    void StopWorker();
    void WorkerMain();
    void OnIconReady();
    void Render();

    void FillRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void StrokeRound(ID2D1DeviceContext* dc, const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color,
                     float width);
    void Label(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, float size, int weight,
               const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align);
    int AddHot(const D2D1_RECT_F& rect, int kind, int index);
    int HitTest(float lx, float ly) const;

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;
    TextRenderer text_;
    bool visible_ = false;

    std::vector<AppEntry> apps_;
    ULONGLONG appsScannedAt_ = 0;
    std::vector<int> order_;  // 过滤后的 app 下标
    std::wstring query_;
    int page_ = 0;

    std::vector<Hot> hots_;
    int hovered_ = -1;
    bool trackingMouse_ = false;

    std::unordered_map<int, ComPtr<ID2D1Bitmap>> icons_;
    std::unordered_set<int> requested_;
    int iconGen_ = 0;

    // 图标线程（进程内常驻，第一次打开启动台时启动）
    std::thread workerThread_;
    std::mutex iconMutex_;
    std::condition_variable iconCv_;
    bool workerStop_ = true;
    std::deque<IconJob> jobs_;
    std::deque<IconReady> ready_;
    std::unordered_map<std::wstring, IconPixels> iconCache_;  // 只由图标线程访问
};

}  // namespace xs
