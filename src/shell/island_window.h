#pragma once

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "core/com_ptr.h"
#include "core/renderer.h"
#include "core/surface.h"
#include "core/text.h"
#include "platform/monitor.h"
#include "services/media_session.h"
#include "services/settings.h"
#include "services/sysmonitor.h"

namespace xs {

// 顶部居中的灵动岛：
//   Sliver   (168x36)  左侧时间 + 右侧音乐跳动条；只在有音乐播放（活动）时显示，
//                      不活动时直接缩回屏幕上沿（只露一条细边，不显示小岛）；鼠标碰到细边直接展开
//   Capsule  (360x56)  旧版中间态（悬停已直接展开，不再进入）
//   Expanded (940x232) 悬停展开的三栏面板（鼠标离开：播放中收回 Sliver，否则直接缩回上沿细边）：
//     左栏：日期 + 大号时钟（冒号紫色/分钟浅白）+ 今日/本周进度条 + 秒表/周几
//     中栏：专辑封面 + 标题/歌手 + 播放进度条与时间 + 上一首/播放暂停/下一首
//     右栏：今天 · 星期X + 大号日期 + 农历与 ISO 周数 + 今日节日标签 + 可翻页月历
//     底部：系统性能实时数据（CPU/内存、网络、磁盘）
// 音频频谱已拆为独立的桌面组件（SpectrumWidget）。
// 纯 GPU 合成、不可激活；隐藏时停止媒体工作线程并释放渲染器。
class IslandWindow {
public:
    enum class State {
        Sliver,
        Capsule,
        Expanded,
    };

    explicit IslandWindow(HINSTANCE hinst);
    ~IslandWindow();

    IslandWindow(const IslandWindow&) = delete;
    IslandWindow& operator=(const IslandWindow&) = delete;

    bool Create();
    // 指定灵动岛所在显示器（设备名，空串 = 主显示器）。
    void SetMonitor(const std::wstring& device);
    // 透明度（不透明/半透明/完全透明）与位置偏移（逻辑像素，相对顶部居中位置）。
    void SetSurfaceStyle(const SurfaceSettings& style);
    void Show();
    void Hide();
    void Toggle();
    bool visible() const noexcept { return visible_; }
    State state() const noexcept { return state_; }

    static const wchar_t* StateName(State s);

private:
    struct CalCell {
        int year = 0;
        int month = 0;
        int day = 0;
        bool inMonth = true;
        bool today = false;
        bool weekend = false;
        int dot = 0;  // 0 无，1 节气（灰点），2 节日（红点），3 今天（白点）
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureRenderer();
    void ReleaseRenderer();
    void ResolveMonitor(bool logChange);
    bool MonitorRect(RECT* out) const;
    void ApplyGeometry();
    void SetState(State next);
    void StartCollapse(UINT ms);
    void CancelCollapse();
    void CollapseFromExpanded();
    bool CursorInHoverZone() const;
    void ScheduleTuck(UINT delayMs);
    void CancelTuck();
    void StartSlide(bool tuck);
    void UpdateBarsTimer();
    bool MediaPlaying() const { return mediaState_.present && mediaState_.playing; }
    void UpdateClockAndStats(bool force);
    void RebuildDateTexts(const SYSTEMTIME& st);
    void BuildCalendar();
    void Render();
    void DrawExpanded(ID2D1DeviceContext* dc, float W, float H, ID2D1SolidColorBrush* brush);
    void DrawMediaButtons(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* brush);
    void EnsureCoverBitmap(ID2D1DeviceContext* dc);
    bool HitMediaButton(float lx, float ly, int* which) const;
    int HitCalendarArrow(float lx, float ly) const;
    float DpiScale() const;
    float LogicalWidth(State s) const;
    float LogicalHeight(State s) const;

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    MonitorInfo monitor_;         // 当前所在显示器
    std::wstring monitorDevice_;  // 期望的显示器设备名（空 = 主显示器）
    SurfaceSettings style_;       // 背景透明度与位置偏移（桌面美化里逐项设置）
    UINT dpi_ = 96;               // 当前布局 DPI
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;
    TextRenderer text_;
    bool textReady_ = false;

    State state_ = State::Sliver;
    bool visible_ = false;
    bool trackingMouse_ = false;

    MediaSessionMonitor media_;
    MediaState mediaState_;
    SystemMonitor sysmon_;
    SystemStats stats_;

    // 文本缓存
    std::wstring clockText_;       // "HH:MM"
    std::wstring dateText_;        // "12月31日 周四"（Capsule）
    std::wstring dateShortText_;   // "1月1日"
    std::wstring weekShortText_;   // "周五"
    std::wstring todayLine_;       // "今天 · 星期五"
    std::wstring dayNumberText_;   // "1"
    std::wstring lunarLine_;       // "冬月廿四 · 第53周"
    std::wstring tagText_;         // "今日 · 元旦节"
    std::wstring timeFullText_;    // "19:13:40"
    std::wstring weekPosText_;     // "周5/7"
    std::wstring monthTitle_;      // "一月"
    std::wstring yearTitle_;       // "2027"
    std::wstring perfLine_;        // "CPU 12%  内存 64%    ↓ …  ↑ …    磁盘 读 …  写 …"

    int lastYear_ = -1;
    int lastMonth_ = -1;
    int lastHour_ = -1;
    int lastMinute_ = -1;
    int lastDay_ = -1;
    int todayYear_ = 0;
    int todayMonth_ = 0;
    int todayDay_ = 0;
    int todayPct_ = 0;
    int weekPct_ = 0;
    int calYear_ = 0;
    int calMonth_ = 0;
    std::vector<CalCell> calCells_;

    std::shared_ptr<const std::vector<uint8_t>> coverSource_;
    ComPtr<ID2D1Bitmap1> coverBitmap_;

    UINT_PTR clockTimer_ = 0;
    UINT_PTR collapseTimer_ = 0;
    UINT_PTR tuckTimer_ = 0;
    UINT_PTR slideTimer_ = 0;
    UINT_PTR barsTimer_ = 0;
    float slide_ = 0.0f;        // 0 = 完全滑出，1 = 缩回上沿
    float slideTarget_ = 0.0f;
    float barsPhase_ = 0.0f;
    ULONGLONG lastSlideTickMs_ = 0;
};

// 纯函数（单测覆盖）：时间 "HH:MM"、日期 "12月31日 周四"、统计行 "CPU 12%  内存 64%"
inline std::wstring IslandFormatClock(const SYSTEMTIME& st) {
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02u:%02u", st.wHour, st.wMinute);
    return buf;
}

inline std::wstring IslandFormatFullClock(const SYSTEMTIME& st) {
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02u:%02u:%02u", st.wHour, st.wMinute, st.wSecond);
    return buf;
}

inline std::wstring IslandFormatMonthDay(const SYSTEMTIME& st) {
    wchar_t buf[32]{};
    swprintf_s(buf, L"%u月%u日", st.wMonth, st.wDay);
    return buf;
}

// 周日=0..周六=6 -> "周日".."周六" / "星期日".."星期六"
inline const wchar_t* IslandWeekdayShort(int wday) {
    static const wchar_t* kShort[] = {L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六"};
    return kShort[(wday >= 0 && wday < 7) ? wday : 0];
}

inline std::wstring IslandFormatDate(const SYSTEMTIME& st) {
    const int wd = (st.wDayOfWeek >= 0 && st.wDayOfWeek < 7) ? st.wDayOfWeek : 0;
    wchar_t buf[48]{};
    swprintf_s(buf, L"%u月%u日 %ls", st.wMonth, st.wDay, IslandWeekdayShort(wd));
    return buf;
}

// 今日时间进度（0..100）：minutesOfDay = hour*60+minute
inline int IslandTimeProgressPercent(int minutesOfDay) {
    if (minutesOfDay < 0) minutesOfDay = 0;
    if (minutesOfDay > 1440) minutesOfDay = 1440;
    return static_cast<int>(lround(minutesOfDay * 100.0 / 1440.0));
}

// 本周时间进度（0..100）：weekdayMon0 = 0(周一)..6(周日)
inline int IslandWeekProgressPercent(int weekdayMon0, int minutesOfDay) {
    if (weekdayMon0 < 0) weekdayMon0 = 0;
    if (weekdayMon0 > 6) weekdayMon0 = 6;
    if (minutesOfDay < 0) minutesOfDay = 0;
    if (minutesOfDay > 1440) minutesOfDay = 1440;
    return static_cast<int>(lround((weekdayMon0 * 1440 + minutesOfDay) * 100.0 / 10080.0));
}

inline std::wstring IslandFormatStatsLine(const SystemStats& stats) {
    wchar_t buf[96]{};
    swprintf_s(buf, L"CPU %d%%  内存 %d%%", static_cast<int>(lround(stats.cpuPercent)),
               static_cast<int>(lround(stats.memPercent)));
    return buf;
}

// 磁盘读写速率行："磁盘 读 0 B/s  写 0 B/s"、"磁盘 读 12.3 MB/s  写 1.5 MB/s"
inline std::wstring IslandFormatDiskLine(const SystemStats& stats) {
    return L"磁盘 读 " + FormatNetRate(stats.diskReadBytesPerSec) + L"  写 " +
           FormatNetRate(stats.diskWriteBytesPerSec);
}

}  // namespace xs
