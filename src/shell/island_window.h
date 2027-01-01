#pragma once

#include <windows.h>

#include <memory>
#include <string>

#include "core/renderer.h"
#include "core/surface.h"
#include "core/text.h"
#include "platform/monitor.h"
#include "services/media_session.h"
#include "services/settings.h"
#include "services/spectrum.h"
#include "services/sysmonitor.h"

namespace xs {

// 顶部居中的灵动岛：
//   Sliver   (168x36)  时钟 + 播放指示点
//   Capsule  (360x56)  悬停展开：时钟/日期 + 媒体标题或 CPU/内存
//   Expanded (440x172) 点击展开：时钟、系统监控、媒体信息与控制按钮、实时频谱
// 纯 GPU 合成、不可激活；隐藏时停止媒体/频谱工作线程并释放渲染器。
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
    void UpdateClockAndStats(bool force);
    void Render();
    void DrawMediaButtons(ID2D1DeviceContext* dc, float W, float H, float s, ID2D1SolidColorBrush* brush);
    bool HitMediaButton(float lx, float ly, int* which) const;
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
    SpectrumCapture spectrum_;
    SystemMonitor sysmon_;
    SystemStats stats_;
    std::wstring clockText_;
    std::wstring dateText_;
    std::wstring cpuText_;
    std::wstring ramText_;
    std::wstring netText_;
    std::wstring diskText_;
    int lastHour_ = -1;
    int lastMinute_ = -1;
    int lastDay_ = -1;
    float bands_[kSpectrumBands]{};
    float drawnBands_[kSpectrumBands]{};

    UINT_PTR clockTimer_ = 0;
    UINT_PTR collapseTimer_ = 0;
};

// 纯函数（单测覆盖）：时间 "HH:MM"、日期 "12月31日 周四"、统计行 "CPU 12%  内存 64%"
inline std::wstring IslandFormatClock(const SYSTEMTIME& st) {
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02u:%02u", st.wHour, st.wMinute);
    return buf;
}

inline std::wstring IslandFormatDate(const SYSTEMTIME& st) {
    static const wchar_t* kWeek[] = {L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六"};
    const int wd = (st.wDayOfWeek >= 0 && st.wDayOfWeek < 7) ? st.wDayOfWeek : 0;
    wchar_t buf[48]{};
    swprintf_s(buf, L"%u月%u日 %ls", st.wMonth, st.wDay, kWeek[wd]);
    return buf;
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
