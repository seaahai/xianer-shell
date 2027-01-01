#include "shell/island_window.h"

#include <d2d1_1helper.h>
#include <objbase.h>
#include <windowsx.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "platform/image_decode.h"
#include "platform/log.h"
#include "services/lunar.h"

namespace xs {
namespace {

constexpr wchar_t kIslandClass[] = L"XianerShell.Island";

// 逻辑像素（96 DPI）
constexpr float kSliverW = 168.0f;
constexpr float kSliverH = 36.0f;
constexpr float kCapsuleW = 360.0f;
constexpr float kCapsuleH = 56.0f;
constexpr float kExpandedW = 940.0f;
constexpr float kExpandedH = 232.0f;
constexpr float kPanelRadius = 16.0f;
constexpr float kTopMargin = 10.0f;

constexpr UINT kMsgMedia = WM_APP + 501;
constexpr UINT_PTR kTimerClock = 1;
constexpr UINT_PTR kTimerCollapse = 2;
constexpr UINT_PTR kTimerTuck = 3;
constexpr UINT_PTR kTimerSlide = 4;
constexpr UINT_PTR kTimerBars = 5;
constexpr float kTuckPeek = 6.0f;                  // 缩回上沿时露出的圆角底边高度（逻辑 px）
constexpr UINT kTuckDelayMs = 1600;                // 不活动后多久自动缩回
constexpr ULONGLONG kSlideDurationMs = 160;        // 滑出/缩回动画时长

// 左栏
constexpr float kLeftX = 28.0f;
constexpr float kLeftBlockW = 92.0f;
constexpr float kLeftGap = 19.0f;
constexpr float kLeftCX = 130.0f;  // 日期行/大时钟中心

// 中栏
constexpr float kCoverX = 271.0f;
constexpr float kCoverY = 20.0f;
constexpr float kCoverSize = 63.0f;
constexpr float kMidTextX = 345.0f;
constexpr float kBarX = 312.0f;
constexpr float kBarW = 168.0f;
constexpr float kBarY = 117.5f;
constexpr float kBarH = 3.5f;
constexpr float kBtnCX[3] = {343.0f, 411.0f, 479.0f};
constexpr float kBtnCY = 168.0f;
constexpr float kBtnHitR = 26.0f;

// 右栏
constexpr float kDateX = 570.0f;
constexpr float kTagW = 108.0f;
constexpr float kCalX = 726.0f;
constexpr float kCalCellW = 28.0f;
constexpr float kCalTop = 79.0f;
constexpr float kCalRowH = 23.6f;
constexpr float kCalRadius = 10.8f;
constexpr float kCalArrowLX = 890.0f;
constexpr float kCalArrowRX = 916.0f;
constexpr float kCalArrowY = 36.0f;

D2D1_COLOR_F Rgba(float r, float g, float b, float a = 1.0f) { return D2D1::ColorF(r, g, b, a); }

const D2D1_COLOR_F kPurple = Rgba(0.400f, 0.408f, 0.961f);  // #6668F5
const D2D1_COLOR_F kWhite = Rgba(0.96f, 0.97f, 0.99f, 0.97f);
const D2D1_COLOR_F kLightWhite = Rgba(0.902f, 0.910f, 0.984f);  // #E6E8FB
const D2D1_COLOR_F kRed = Rgba(1.0f, 0.271f, 0.227f);          // #FF453A
const D2D1_COLOR_F kGray = Rgba(0.62f, 0.63f, 0.67f, 0.86f);
const D2D1_COLOR_F kSoftGray = Rgba(0.70f, 0.71f, 0.76f, 0.90f);

int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::wstring FormatMediaTime(int64_t ms) {
    if (ms < 0) ms = 0;
    const int64_t totalSec = ms / 1000;
    const int64_t h = totalSec / 3600;
    const int64_t m = (totalSec % 3600) / 60;
    const int64_t s = totalSec % 60;
    wchar_t buf[32]{};
    if (h > 0) {
        swprintf_s(buf, L"%lld:%02lld:%02lld", h, m, s);
    } else {
        swprintf_s(buf, L"%lld:%02lld", m, s);
    }
    return buf;
}

}  // namespace

const wchar_t* IslandWindow::StateName(State s) {
    switch (s) {
        case State::Sliver:
            return L"sliver";
        case State::Capsule:
            return L"capsule";
        case State::Expanded:
            return L"expanded";
    }
    return L"?";
}

IslandWindow::IslandWindow(HINSTANCE hinst) : hinst_(hinst) {}

IslandWindow::~IslandWindow() {
    if (hwnd_) {
        if (clockTimer_) KillTimer(hwnd_, clockTimer_);
        if (collapseTimer_) KillTimer(hwnd_, collapseTimer_);
        if (tuckTimer_) KillTimer(hwnd_, tuckTimer_);
        if (slideTimer_) KillTimer(hwnd_, slideTimer_);
        if (barsTimer_) KillTimer(hwnd_, barsTimer_);
    }
    clockTimer_ = 0;
    collapseTimer_ = 0;
    tuckTimer_ = 0;
    slideTimer_ = 0;
    barsTimer_ = 0;
    media_.Stop();
    ReleaseRenderer();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (hinst_) UnregisterClassW(kIslandClass, hinst_);
}

float IslandWindow::DpiScale() const { return UiScaleForDpi(dpi_); }

void IslandWindow::ResolveMonitor(bool logChange) {
    bool found = false;
    MonitorInfo m = FindMonitor(monitorDevice_, &found);
    if (!found && !monitorDevice_.empty()) {
        log::Line(L"Island: monitor '%ls' not available, falling back to primary '%ls'", monitorDevice_.c_str(),
                  m.device.c_str());
    }
    monitor_ = std::move(m);
    const UINT newDpi = monitor_.dpiX ? monitor_.dpiX : 96;
    if (logChange || newDpi != dpi_) {
        log::Line(L"Island: monitor '%ls' %dx%d @ %u DPI (scale %.2f)", monitor_.device.c_str(),
                  RectWidth(monitor_.bounds), RectHeight(monitor_.bounds), newDpi, UiScaleForDpi(newDpi));
    }
    dpi_ = newDpi;
}

bool IslandWindow::MonitorRect(RECT* out) const {
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (monitor_.handle && GetMonitorInfoW(monitor_.handle, &mi)) {
        *out = mi.rcMonitor;
        return true;
    }
    if (monitor_.handle) *out = monitor_.bounds;
    else *out = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    return false;
}

float IslandWindow::LogicalWidth(State s) const {
    switch (s) {
        case State::Sliver:
            return kSliverW;
        case State::Capsule:
            return kCapsuleW;
        case State::Expanded:
            return kExpandedW;
    }
    return kSliverW;
}

float IslandWindow::LogicalHeight(State s) const {
    switch (s) {
        case State::Sliver:
            return kSliverH;
        case State::Capsule:
            return kCapsuleH;
        case State::Expanded:
            return kExpandedH;
    }
    return kSliverH;
}

bool IslandWindow::Create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &IslandWindow::WndProc;
    wc.hInstance = hinst_;
    wc.lpszClassName = kIslandClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) {
        log::Line(L"Island: RegisterClassEx failed: %lu", GetLastError());
        return false;
    }
    const DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    hwnd_ = CreateWindowExW(exStyle, kIslandClass, L"Xianer Island", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hinst_,
                            this);
    if (!hwnd_) {
        log::Line(L"Island: CreateWindowEx failed: %lu", GetLastError());
        return false;
    }
    ResolveMonitor(true);
    return true;
}

void IslandWindow::SetMonitor(const std::wstring& device) {
    if (monitorDevice_ == device) return;
    monitorDevice_ = device;
    if (!hwnd_) return;
    ResolveMonitor(true);
    if (visible_ && renderer_) {
        ApplyGeometry();
        Render();
    }
}

bool IslandWindow::EnsureRenderer() {
    if (!renderer_) {
        renderer_ = std::make_unique<Renderer>();
        if (!renderer_->Init(hwnd_)) {
            log::Line(L"Island: renderer init failed");
            renderer_.reset();
            return false;
        }
    }
    if (!textReady_) textReady_ = text_.Init();
    return true;
}

void IslandWindow::ReleaseRenderer() {
    coverBitmap_.Reset();
    coverSource_.reset();
    surface_.Destroy();
    renderer_.reset();
}

void IslandWindow::SetSurfaceStyle(const SurfaceSettings& style) {
    if (style.opacity == style_.opacity && style.offsetX == style_.offsetX && style.offsetY == style_.offsetY) {
        return;
    }
    style_ = style;
    if (!hwnd_ || !renderer_) return;
    ApplyGeometry();
    if (visible_) Render();
    log::Line(L"Island: surface opacity %d offset %d,%d", style_.opacity, style_.offsetX, style_.offsetY);
}

void IslandWindow::ApplyGeometry() {
    if (!hwnd_ || !renderer_) return;
    const float s = DpiScale();
    const UINT pw = static_cast<UINT>(std::lround(LogicalWidth(state_) * s));
    const UINT ph = static_cast<UINT>(std::lround(LogicalHeight(state_) * s));
    RECT area{};
    MonitorRect(&area);
    int x = area.left + (RectWidth(area) - static_cast<int>(pw)) / 2;
    if (static_cast<int>(pw) > RectWidth(area)) x = area.left;
    int y = area.top + static_cast<int>(std::lround(kTopMargin * s));
    // 桌面美化里的位置调整：逻辑像素偏移，并始终收拢在所在显示器内
    x += static_cast<int>(std::lround(style_.offsetX * s));
    y += static_cast<int>(std::lround(style_.offsetY * s));
    // 安全收拢：窗口始终留在目标显示器内（超高/超宽时贴左上角）
    x = std::max<int>(area.left, std::min<int>(x, area.right - static_cast<int>(pw)));
    if (state_ == State::Sliver && slide_ > 0.0f) {
        // 缩回上沿：窗口向上滑动到只露出底部 kTuckPeek 高的圆角细边（允许部分移出屏幕）
        const float basePx = static_cast<float>(y - area.top);
        const float shiftPx = basePx + (LogicalHeight(state_) - kTuckPeek) * s;
        y = area.top + static_cast<int>(std::lround(basePx - slide_ * shiftPx));
    } else {
        y = std::max<int>(area.top, std::min<int>(y, area.bottom - static_cast<int>(ph)));
    }
    if (static_cast<int>(pw) >= RectWidth(area)) x = area.left;
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, static_cast<int>(pw), static_cast<int>(ph), SWP_NOACTIVATE);

    if (!surface_.valid() || surface_.width() != pw || surface_.height() != ph) {
        surface_.Destroy();
        if (!surface_.Create(*renderer_, pw, ph)) {
            log::Line(L"Island: surface create failed (%ux%u)", pw, ph);
        }
    }
}

void IslandWindow::Show() {
    if (!hwnd_) return;
    if (visible_) return;
    if (!EnsureRenderer()) return;
    visible_ = true;
    trackingMouse_ = false;
    state_ = State::Sliver;
    // 启动即处于不活动状态：直接停在上沿细边（不显示小灵动岛）；有音乐播放时 kMsgMedia 再滑出
    slide_ = 1.0f;
    slideTarget_ = 1.0f;
    barsPhase_ = 0.0f;
    mediaState_ = MediaState{};
    coverSource_.reset();
    coverBitmap_.Reset();
    calYear_ = calMonth_ = 0;
    calCells_.clear();
    todayPct_ = weekPct_ = 0;
    perfLine_.clear();
    ApplyGeometry();
    if (clockTimer_) KillTimer(hwnd_, clockTimer_);
    clockTimer_ = SetTimer(hwnd_, kTimerClock, 1000, nullptr);
    media_.Start(hwnd_, kMsgMedia);
    lastYear_ = lastMonth_ = lastHour_ = lastMinute_ = lastDay_ = -1;
    UpdateClockAndStats(true);
    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    Render();
    log::Line(L"Island: shown (tucked to top edge)");
}

void IslandWindow::Hide() {
    if (!hwnd_ || !visible_) return;
    if (clockTimer_) KillTimer(hwnd_, clockTimer_);
    clockTimer_ = 0;
    if (collapseTimer_) KillTimer(hwnd_, collapseTimer_);
    collapseTimer_ = 0;
    if (tuckTimer_) KillTimer(hwnd_, tuckTimer_);
    tuckTimer_ = 0;
    if (slideTimer_) KillTimer(hwnd_, slideTimer_);
    slideTimer_ = 0;
    if (barsTimer_) KillTimer(hwnd_, barsTimer_);
    barsTimer_ = 0;
    slide_ = 0.0f;
    slideTarget_ = 0.0f;
    media_.Stop();
    ShowWindow(hwnd_, SW_HIDE);
    visible_ = false;
    trackingMouse_ = false;
    state_ = State::Sliver;
    ReleaseRenderer();
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
    log::Line(L"Island: hidden");
}

void IslandWindow::Toggle() {
    if (visible_) {
        Hide();
    } else {
        Show();
    }
}

void IslandWindow::StartCollapse(UINT ms) {
    if (!hwnd_) return;
    if (collapseTimer_) KillTimer(hwnd_, collapseTimer_);
    collapseTimer_ = SetTimer(hwnd_, kTimerCollapse, ms, nullptr);
}

void IslandWindow::CancelCollapse() {
    if (collapseTimer_ && hwnd_) KillTimer(hwnd_, collapseTimer_);
    collapseTimer_ = 0;
}

bool IslandWindow::CursorInHoverZone() const {
    if (!hwnd_) return false;
    POINT pt{};
    if (!GetCursorPos(&pt)) return false;
    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return false;
    RECT area{};
    MonitorRect(&area);
    // 展开面板本身 + 面板上方的细边区域（屏幕顶到面板底）都算悬停区：
    // 鼠标停在细边上，或者刚从细边展开时指针还在面板上沿外，都不会被误判为离开
    const LONG top = std::min<LONG>(area.top, wr.top);
    return pt.x >= wr.left && pt.x < wr.right && pt.y >= top && pt.y < wr.bottom;
}

void IslandWindow::CollapseFromExpanded() {
    if (!visible_ || !renderer_) return;
    if (MediaPlaying()) {
        // 播放中（活动态）：回到左侧时间 + 右侧跳动条的小岛
        SetState(State::Sliver);
        return;
    }
    // 不活动：直接从展开面板收成上沿细边，不再显示小灵动岛（避免大小灵动岛来回跳）
    const State prev = state_;
    CancelCollapse();
    if (tuckTimer_) {
        KillTimer(hwnd_, kTimerTuck);
        tuckTimer_ = 0;
    }
    if (slideTimer_) {
        KillTimer(hwnd_, kTimerSlide);
        slideTimer_ = 0;
    }
    state_ = State::Sliver;
    slide_ = 1.0f;
    slideTarget_ = 1.0f;
    trackingMouse_ = false;
    ApplyGeometry();
    UpdateBarsTimer();
    Render();
    log::Line(L"Island: state %ls -> sliver tucked (no sliver shown)", StateName(prev));
}

void IslandWindow::ScheduleTuck(UINT delayMs) {
    if (!hwnd_) return;
    if (tuckTimer_) KillTimer(hwnd_, kTimerTuck);
    tuckTimer_ = SetTimer(hwnd_, kTimerTuck, delayMs, nullptr);
}

void IslandWindow::CancelTuck() {
    if (tuckTimer_ && hwnd_) KillTimer(hwnd_, kTimerTuck);
    tuckTimer_ = 0;
}

void IslandWindow::UpdateBarsTimer() {
    if (!hwnd_) return;
    const bool want = visible_ && state_ == State::Sliver && MediaPlaying() && slide_ < 0.999f;
    if (want && !barsTimer_) {
        barsTimer_ = SetTimer(hwnd_, kTimerBars, 70, nullptr);
    } else if (!want && barsTimer_) {
        KillTimer(hwnd_, kTimerBars);
        barsTimer_ = 0;
    }
}

void IslandWindow::StartSlide(bool tuck) {
    if (!hwnd_ || !visible_) return;
    const float target = tuck ? 1.0f : 0.0f;
    if (slideTarget_ == target && (slide_ == target || slideTimer_)) return;
    slideTarget_ = target;
    lastSlideTickMs_ = static_cast<ULONGLONG>(SteadyNowMs());
    if (!slideTimer_) slideTimer_ = SetTimer(hwnd_, kTimerSlide, 15, nullptr);
    if (tuck) UpdateBarsTimer();
    log::Line(tuck ? L"Island: tuck (auto hide to top edge)" : L"Island: untuck (active)");
}

void IslandWindow::SetState(State next) {
    if (state_ == next) return;
    const State prev = state_;
    state_ = next;
    if (next == State::Expanded) {
        // 展开时一定完全滑出
        CancelTuck();
        if (slideTimer_) {
            KillTimer(hwnd_, kTimerSlide);
            slideTimer_ = 0;
        }
        if (slide_ > 0.0f || slideTarget_ > 0.0f) log::Line(L"Island: untuck (hover)");
        slide_ = 0.0f;
        slideTarget_ = 0.0f;
    }
    if (!visible_ || !renderer_) return;
    ApplyGeometry();
    log::Line(L"Island: state %ls -> %ls (%gx%g logical)", StateName(prev), StateName(next),
              static_cast<double>(LogicalWidth(next)), static_cast<double>(LogicalHeight(next)));
    if (next == State::Sliver) {
        if (MediaPlaying()) {
            CancelTuck();
            StartSlide(false);
        } else if (!trackingMouse_) {
            ScheduleTuck(kTuckDelayMs);
        }
    }
    UpdateBarsTimer();
    Render();
}

void IslandWindow::RebuildDateTexts(const SYSTEMTIME& st) {
    dateShortText_ = IslandFormatMonthDay(st);
    weekShortText_ = IslandWeekdayShort(st.wDayOfWeek);
    dateText_ = IslandFormatDate(st);
    const int mon0 = ((st.wDayOfWeek % 7) + 6) % 7;
    weekPosText_ = L"周" + std::to_wstring(mon0 + 1) + L"/7";
    static const wchar_t* kFullWeek[] = {L"星期日", L"星期一", L"星期二", L"星期三", L"星期四", L"星期五", L"星期六"};
    todayLine_ = std::wstring(L"今天 · ") + kFullWeek[(st.wDayOfWeek >= 0 && st.wDayOfWeek < 7) ? st.wDayOfWeek : 0];
    dayNumberText_ = std::to_wstring(st.wDay);

    const LunarDate ld = SolarToLunar(st.wYear, st.wMonth, st.wDay);
    const int weekNo = IsoWeekNumber(st.wYear, st.wMonth, st.wDay);
    lunarLine_ = LunarDateText(ld) + L" · 第" + std::to_wstring(weekNo) + L"周";

    std::wstring festival = FestivalName(st.wYear, st.wMonth, st.wDay);
    if (festival.empty()) {
        const std::wstring term = SolarTermName(st.wYear, st.wMonth, st.wDay);
        festival = term.empty() ? LunarDateText(ld) : term;
    }
    tagText_ = L"今日 · " + festival;

    todayYear_ = st.wYear;
    todayMonth_ = st.wMonth;
    todayDay_ = st.wDay;
}

void IslandWindow::BuildCalendar() {
    if (calYear_ < 1900 || calYear_ > 2100 || calMonth_ < 1 || calMonth_ > 12) {
        calYear_ = todayYear_ > 0 ? todayYear_ : 2027;
        calMonth_ = todayMonth_ > 0 ? todayMonth_ : 1;
    }
    static const wchar_t* kMonths[] = {L"一月", L"二月", L"三月", L"四月", L"五月", L"六月",
                                       L"七月", L"八月", L"九月", L"十月", L"十一月", L"十二月"};
    monthTitle_ = kMonths[calMonth_ - 1];
    yearTitle_ = std::to_wstring(calYear_);

    const int firstMon = MondayBasedWeekday(calYear_, calMonth_, 1);
    int prevY = calYear_;
    int prevM = calMonth_ - 1;
    if (prevM < 1) {
        prevM = 12;
        --prevY;
    }
    const int prevDays = DaysInMonth(prevY, prevM);
    const int curDays = DaysInMonth(calYear_, calMonth_);
    int nextY = calYear_;
    int nextM = calMonth_ + 1;
    if (nextM > 12) {
        nextM = 1;
        ++nextY;
    }

    calCells_.clear();
    calCells_.reserve(42);
    for (int i = 0; i < 42; ++i) {
        CalCell c;
        const int idx = i - firstMon;
        if (idx < 0) {
            c.year = prevY;
            c.month = prevM;
            c.day = prevDays + idx + 1;
            c.inMonth = false;
        } else if (idx >= curDays) {
            c.year = nextY;
            c.month = nextM;
            c.day = idx - curDays + 1;
            c.inMonth = false;
        } else {
            c.year = calYear_;
            c.month = calMonth_;
            c.day = idx + 1;
            c.inMonth = true;
        }
        c.today = (c.year == todayYear_ && c.month == todayMonth_ && c.day == todayDay_);
        const int wd = MondayBasedWeekday(c.year, c.month, c.day);
        c.weekend = (wd >= 5);
        c.dot = 0;
        if (c.today) {
            c.dot = 3;  // 今天下方白点
        } else if (c.inMonth) {
            if (!FestivalName(c.year, c.month, c.day).empty()) {
                c.dot = 2;  // 节日红点
            } else if (!SolarTermName(c.year, c.month, c.day).empty()) {
                c.dot = 1;  // 节气灰点
            }
        }
        calCells_.push_back(c);
    }
}

void IslandWindow::UpdateClockAndStats(bool force) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    bool changed = false;
    const bool dayChanged = force || st.wYear != lastYear_ || st.wMonth != lastMonth_ || st.wDay != lastDay_;
    if (dayChanged) {
        lastYear_ = st.wYear;
        lastMonth_ = st.wMonth;
        lastDay_ = st.wDay;
        RebuildDateTexts(st);
        calYear_ = st.wYear;
        calMonth_ = st.wMonth;
        BuildCalendar();
        changed = true;
    }
    if (dayChanged || st.wHour != lastHour_ || st.wMinute != lastMinute_) {
        lastHour_ = st.wHour;
        lastMinute_ = st.wMinute;
        clockText_ = IslandFormatClock(st);
        changed = true;
    }
    if (state_ == State::Expanded) {
        timeFullText_ = IslandFormatFullClock(st);
        const int minutes = st.wHour * 60 + st.wMinute;
        const int mon0 = ((st.wDayOfWeek % 7) + 6) % 7;
        const int todayPct = IslandTimeProgressPercent(minutes);
        const int weekPct = IslandWeekProgressPercent(mon0, minutes);
        if (todayPct != todayPct_ || weekPct != weekPct_) {
            todayPct_ = todayPct;
            weekPct_ = weekPct;
            changed = true;
        }
        stats_ = sysmon_.Sample();
        const std::wstring perf = IslandFormatStatsLine(stats_) + L"   ·   ↓ " +
                                  FormatNetRate(stats_.netRecvBytesPerSec) + L"  ↑ " +
                                  FormatNetRate(stats_.netSendBytesPerSec) + L"   ·   " + IslandFormatDiskLine(stats_);
        if (perf != perfLine_) {
            perfLine_ = perf;
            changed = true;
        }
        // 展开态显示到秒，秒数每秒变化，保证进度条与秒表按秒刷新
        changed = true;
    }
    if (changed && visible_) Render();
}

int IslandWindow::HitCalendarArrow(float lx, float ly) const {
    if (state_ != State::Expanded) return -1;
    const float dy = ly - kCalArrowY;
    const float dxl = lx - kCalArrowLX;
    if (dxl * dxl + dy * dy <= 14.0f * 14.0f) return 0;
    const float dxr = lx - kCalArrowRX;
    if (dxr * dxr + dy * dy <= 14.0f * 14.0f) return 1;
    return -1;
}

bool IslandWindow::HitMediaButton(float lx, float ly, int* which) const {
    if (state_ != State::Expanded || !mediaState_.present) return false;
    for (int i = 0; i < 3; ++i) {
        const float dx = lx - kBtnCX[i];
        const float dy = ly - kBtnCY;
        if (dx * dx + dy * dy <= kBtnHitR * kBtnHitR) {
            if (which) *which = i;
            return true;
        }
    }
    return false;
}

void IslandWindow::EnsureCoverBitmap(ID2D1DeviceContext* dc) {
    if (mediaState_.art == coverSource_) return;
    coverSource_ = mediaState_.art;
    coverBitmap_.Reset();
    if (!coverSource_ || coverSource_->empty() || !dc) return;
    DecodedImage img;
    if (!DecodeImageToBgra(coverSource_->data(), coverSource_->size(), img) || img.empty()) {
        log::Line(L"Island: cover decode failed (%zu bytes)", coverSource_->size());
        return;
    }
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> bmp;
    if (SUCCEEDED(dc->CreateBitmap(D2D1::SizeU(img.width, img.height), img.bgra.data(), img.width * 4, &props,
                                   bmp.Put())) &&
        bmp) {
        coverBitmap_ = std::move(bmp);
    }
}

void IslandWindow::DrawMediaButtons(ID2D1DeviceContext* dc, ID2D1SolidColorBrush* brush) {
    if (!renderer_ || !dc || !brush) return;
    const float alpha = mediaState_.present ? 0.96f : 0.30f;

    auto fillTriangle = [&](float cx, float cy, float hw, float hh, bool pointRight) {
        ComPtr<ID2D1PathGeometry> geo;
        if (FAILED(renderer_->d2dFactory()->CreatePathGeometry(geo.Put())) || !geo) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(geo->Open(sink.Put())) || !sink) return;
        if (pointRight) {
            sink->BeginFigure(D2D1::Point2F(cx - hw, cy - hh), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx + hw, cy));
            sink->AddLine(D2D1::Point2F(cx - hw, cy + hh));
        } else {
            sink->BeginFigure(D2D1::Point2F(cx + hw, cy - hh), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx - hw, cy));
            sink->AddLine(D2D1::Point2F(cx + hw, cy + hh));
        }
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        dc->FillGeometry(geo.Get(), brush);
    };
    auto bar = [&](float x0, float y0, float x1, float y1, float r) {
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x0, y0, x1, y1), r, r);
        dc->FillRoundedRectangle(&rr, brush);
    };

    brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, alpha));
    for (int i = 0; i < 3; ++i) {
        const float cx = kBtnCX[i];
        const float cy = kBtnCY;
        if (i == 0) {
            fillTriangle(cx - 1.5f, cy, 9.0f, 10.0f, false);
            bar(cx + 8.5f, cy - 10.0f, cx + 11.5f, cy + 10.0f, 1.4f);
        } else if (i == 2) {
            fillTriangle(cx + 1.5f, cy, 9.0f, 10.0f, true);
            bar(cx - 11.5f, cy - 10.0f, cx - 8.5f, cy + 10.0f, 1.4f);
        } else if (mediaState_.playing) {
            // 暂停：两条圆角竖条
            bar(cx - 9.5f, cy - 10.5f, cx - 3.0f, cy + 10.5f, 1.6f);
            bar(cx + 3.0f, cy - 10.5f, cx + 9.5f, cy + 10.5f, 1.6f);
        } else {
            // 播放：右三角
            fillTriangle(cx + 1.5f, cy, 10.0f, 11.0f, true);
        }
    }
}

void IslandWindow::DrawExpanded(ID2D1DeviceContext* dc, float W, float H, ID2D1SolidColorBrush* brush) {
    const float bgFactor = SurfaceOpacityFactor(style_.opacity);
    auto text = [&](const std::wstring& str, float size, int weight, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color,
                    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
        IDWriteTextFormat* fmt = text_.Format(size, weight, align);
        text_.Draw(dc, str, rect, fmt, color);
    };

    // 面板背景：深色渐变 + 高光描边
    if (bgFactor > 0.0f) {
        const D2D1_ROUNDED_RECT body =
            D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), kPanelRadius, kPanelRadius);
        bool filled = false;
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, Rgba(0.080f, 0.086f, 0.122f, bgFactor)},
            {1.0f, Rgba(0.035f, 0.037f, 0.054f, bgFactor)},
        };
        ComPtr<ID2D1GradientStopCollection> stopColl;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, stopColl.Put())) && stopColl) {
            ComPtr<ID2D1LinearGradientBrush> grad;
            if (SUCCEEDED(dc->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, H)),
                    stopColl.Get(), grad.Put())) &&
                grad) {
                dc->FillRoundedRectangle(&body, grad.Get());
                filled = true;
            }
        }
        if (!filled) {
            brush->SetColor(Rgba(0.045f, 0.048f, 0.065f, bgFactor));
            dc->FillRoundedRectangle(&body, brush);
        }
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.12f * bgFactor));
        dc->DrawRoundedRectangle(&body, brush, 1.0f);
    }

    // 中栏与右栏之间的细分隔线
    brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.07f));
    dc->DrawLine(D2D1::Point2F(562.0f, 26.0f), D2D1::Point2F(562.0f, 204.0f), brush, 1.0f);

    // ---------------- 左栏 ----------------
    text(dateShortText_, 14.5f, 600, D2D1::RectF(kLeftX, 34.0f, 134.0f, 54.0f), kWhite, DWRITE_TEXT_ALIGNMENT_TRAILING);
    text(weekShortText_, 14.5f, 600, D2D1::RectF(140.0f, 34.0f, 210.0f, 54.0f), kPurple);

    const std::wstring hourPart = clockText_.size() >= 3 ? clockText_.substr(0, 3) : clockText_;
    const std::wstring minPart = clockText_.size() >= 5 ? clockText_.substr(3) : L"";
    text(hourPart, 58.0f, 600, D2D1::RectF(20.0f, 62.0f, 137.0f, 136.0f), kPurple, DWRITE_TEXT_ALIGNMENT_TRAILING);
    text(minPart, 58.0f, 600, D2D1::RectF(137.0f, 62.0f, 280.0f, 136.0f), kLightWhite);

    const float barY = 161.5f;
    const float barH = 3.5f;
    auto progress = [&](float x, float pct, const D2D1_COLOR_F& fill) {
        const float r = barH * 0.5f;
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.14f));
        const D2D1_ROUNDED_RECT track =
            D2D1::RoundedRect(D2D1::RectF(x, barY, x + kLeftBlockW, barY + barH), r, r);
        dc->FillRoundedRectangle(&track, brush);
        const float frac = std::clamp(pct / 100.0f, 0.0f, 1.0f);
        const float fw = std::max(barH, kLeftBlockW * frac);
        brush->SetColor(fill);
        const D2D1_ROUNDED_RECT bar = D2D1::RoundedRect(D2D1::RectF(x, barY, x + fw, barY + barH), r, r);
        dc->FillRoundedRectangle(&bar, brush);
    };

    text(L"今日", 11.5f, 500, D2D1::RectF(kLeftX, 138.0f, kLeftX + 40.0f, 160.0f), kPurple);
    text(std::to_wstring(todayPct_) + L"%", 12.0f, 600, D2D1::RectF(kLeftX + 40.0f, 138.0f, kLeftX + kLeftBlockW, 160.0f),
         kWhite, DWRITE_TEXT_ALIGNMENT_TRAILING);
    progress(kLeftX, static_cast<float>(todayPct_), kPurple);

    const float x2 = kLeftX + kLeftBlockW + kLeftGap;
    text(L"本周", 11.5f, 500, D2D1::RectF(x2, 138.0f, x2 + 40.0f, 160.0f), kSoftGray);
    text(std::to_wstring(weekPct_) + L"%", 12.0f, 600, D2D1::RectF(x2 + 40.0f, 138.0f, x2 + kLeftBlockW, 160.0f), kWhite,
         DWRITE_TEXT_ALIGNMENT_TRAILING);
    progress(x2, static_cast<float>(weekPct_), Rgba(0.86f, 0.87f, 0.92f, 0.95f));

    text(timeFullText_, 10.5f, 400, D2D1::RectF(kLeftX, 172.0f, kLeftX + 100.0f, 190.0f), kGray);
    text(weekPosText_, 10.5f, 400, D2D1::RectF(x2, 172.0f, x2 + kLeftBlockW, 190.0f), kGray);

    // ---------------- 中栏 ----------------
    // 专辑封面（圆角裁切）或占位
    const D2D1_RECT_F coverRect = D2D1::RectF(kCoverX, kCoverY, kCoverX + kCoverSize, kCoverY + kCoverSize);
    bool drewCover = false;
    if (coverBitmap_) {
        ComPtr<ID2D1RoundedRectangleGeometry> geo;
        if (SUCCEEDED(renderer_->d2dFactory()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(coverRect, 12.0f, 12.0f),
                                                                              geo.Put())) &&
            geo) {
            const D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(coverRect, geo.Get());
            dc->PushLayer(&lp, nullptr);
            dc->DrawBitmap(coverBitmap_.Get(), coverRect, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
            dc->PopLayer();
            drewCover = true;
        }
    }
    if (!drewCover) {
        const D2D1_ROUNDED_RECT coverBg = D2D1::RoundedRect(coverRect, 12.0f, 12.0f);
        bool filled = false;
        const D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, Rgba(0.26f, 0.25f, 0.56f, 0.95f)},
            {1.0f, Rgba(0.11f, 0.115f, 0.22f, 0.95f)},
        };
        ComPtr<ID2D1GradientStopCollection> stopColl;
        if (SUCCEEDED(dc->CreateGradientStopCollection(stops, 2, stopColl.Put())) && stopColl) {
            ComPtr<ID2D1LinearGradientBrush> grad;
            if (SUCCEEDED(dc->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(coverRect.left, coverRect.top),
                                                        D2D1::Point2F(coverRect.right, coverRect.bottom)),
                    stopColl.Get(), grad.Put())) &&
                grad) {
                dc->FillRoundedRectangle(&coverBg, grad.Get());
                filled = true;
            }
        }
        if (!filled) {
            brush->SetColor(Rgba(0.16f, 0.17f, 0.30f, 0.94f));
            dc->FillRoundedRectangle(&coverBg, brush);
        }
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.10f));
        dc->DrawRoundedRectangle(&coverBg, brush, 1.0f);
        text(L"♪", 26.0f, 400, coverRect, Rgba(1.0f, 1.0f, 1.0f, 0.72f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    const bool hasMedia = mediaState_.present;
    if (hasMedia) {
        text(mediaState_.title, 15.5f, 600, D2D1::RectF(kMidTextX, 28.0f, 556.0f, 50.0f), kWhite);
        text(mediaState_.artist.empty() ? mediaState_.app : mediaState_.artist, 12.0f, 400,
             D2D1::RectF(kMidTextX, 50.0f, 556.0f, 68.0f), Rgba(0.68f, 0.69f, 0.73f, 0.90f));
    } else {
        text(L"没有正在播放的媒体", 13.0f, 500, D2D1::RectF(kMidTextX, 36.0f, 556.0f, 58.0f), kGray);
    }

    // 播放进度条与时间
    const int64_t durMs = hasMedia ? mediaState_.durationMs : 0;
    int64_t posMs = 0;
    if (hasMedia && durMs > 0) {
        posMs = mediaState_.positionMs;
        if (mediaState_.playing && mediaState_.positionStampMs > 0) {
            posMs += SteadyNowMs() - mediaState_.positionStampMs;
        }
        posMs = std::clamp<int64_t>(posMs, 0, durMs);
    }
    const float frac = durMs > 0 ? static_cast<float>(posMs) / static_cast<float>(durMs) : 0.0f;
    if (durMs > 0) {
        // 播放器没有上报时长（例如网易云音乐 SMTC）时不画空轨道，避免看起来像卡在 0%
        const float r = kBarH * 0.5f;
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.22f));
        const D2D1_ROUNDED_RECT track = D2D1::RoundedRect(D2D1::RectF(kBarX, kBarY, kBarX + kBarW, kBarY + kBarH), r, r);
        dc->FillRoundedRectangle(&track, brush);
        if (frac > 0.0f) {
            const float fw = std::max(kBarH, kBarW * std::clamp(frac, 0.0f, 1.0f));
            brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.95f));
            const D2D1_ROUNDED_RECT played = D2D1::RoundedRect(D2D1::RectF(kBarX, kBarY, kBarX + fw, kBarY + kBarH), r, r);
            dc->FillRoundedRectangle(&played, brush);
        }
        if (durMs > 0) {
            // 播放位置小圆点
            const float tx = kBarX + kBarW * std::clamp(frac, 0.0f, 1.0f);
            const float ty = kBarY + kBarH * 0.5f;
            brush->SetColor(Rgba(0.400f, 0.408f, 0.961f, 0.35f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty), 6.2f, 6.2f), brush);
            brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.98f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty), 4.0f, 4.0f), brush);
        }
    }
    if (durMs > 0) {
        const std::wstring leftTime = FormatMediaTime(posMs);
        const std::wstring rightTime = L"-" + FormatMediaTime(durMs - posMs);
        text(leftTime, 10.5f, 400, D2D1::RectF(248.0f, 109.0f, 302.0f, 127.0f), kGray, DWRITE_TEXT_ALIGNMENT_TRAILING);
        text(rightTime, 10.5f, 400, D2D1::RectF(488.0f, 109.0f, 562.0f, 127.0f), kGray);
    }

    DrawMediaButtons(dc, brush);

    // ---------------- 右栏：今日日期 ----------------
    text(todayLine_, 15.0f, 600, D2D1::RectF(kDateX, 28.0f, 712.0f, 50.0f), kRed);
    text(dayNumberText_, 54.0f, 600, D2D1::RectF(kDateX - 2.0f, 46.0f, 704.0f, 116.0f), kWhite);
    text(lunarLine_, 11.5f, 400, D2D1::RectF(kDateX, 102.0f, 712.0f, 120.0f), kGray);

    const D2D1_RECT_F tagRect = D2D1::RectF(kDateX, 181.0f, kDateX + kTagW, 206.0f);
    brush->SetColor(Rgba(0.161f, 0.043f, 0.035f, 0.92f));
    const D2D1_ROUNDED_RECT tagRR = D2D1::RoundedRect(tagRect, 12.5f, 12.5f);
    dc->FillRoundedRectangle(&tagRR, brush);
    brush->SetColor(Rgba(1.0f, 0.271f, 0.227f, 0.28f));
    dc->DrawRoundedRectangle(&tagRR, brush, 1.0f);
    text(tagText_, 11.0f, 500, tagRect, Rgba(1.0f, 0.62f, 0.58f, 0.97f), DWRITE_TEXT_ALIGNMENT_CENTER);

    // ---------------- 右栏：月历 ----------------
    text(monthTitle_, 12.5f, 600, D2D1::RectF(kCalX, 26.0f, kCalX + 48.0f, 46.0f), kWhite);
    text(yearTitle_, 12.5f, 500, D2D1::RectF(kCalX + 50.0f, 26.0f, kCalX + 110.0f, 46.0f), kGray);
    auto chevron = [&](float cx, float cy, bool pointLeft) {
        const float dx = pointLeft ? 2.4f : -2.4f;
        brush->SetColor(Rgba(0.86f, 0.87f, 0.92f, 0.80f));
        dc->DrawLine(D2D1::Point2F(cx + dx, cy - 4.6f), D2D1::Point2F(cx - dx, cy), brush, 1.6f);
        dc->DrawLine(D2D1::Point2F(cx - dx, cy), D2D1::Point2F(cx + dx, cy + 4.6f), brush, 1.6f);
    };
    chevron(kCalArrowLX, kCalArrowY, true);
    chevron(kCalArrowRX, kCalArrowY, false);

    static const wchar_t* kWeekHeads[] = {L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
    for (int i = 0; i < 7; ++i) {
        const float cx = kCalX + kCalCellW * (static_cast<float>(i) + 0.5f);
        text(kWeekHeads[i], 10.5f, 500, D2D1::RectF(cx - 14.0f, 50.0f, cx + 14.0f, 66.0f),
             Rgba(0.62f, 0.63f, 0.68f, 0.78f), DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    for (int i = 0; i < static_cast<int>(calCells_.size()) && i < 42; ++i) {
        const CalCell& c = calCells_[static_cast<size_t>(i)];
        const int row = i / 7;
        const int col = i % 7;
        const float cx = kCalX + kCalCellW * (static_cast<float>(col) + 0.5f);
        const float cy = kCalTop + kCalRowH * static_cast<float>(row);
        if (c.today) {
            brush->SetColor(kRed);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), kCalRadius, kCalRadius), brush);
            brush->SetColor(Rgba(1.0f, 0.5f, 0.45f, 0.35f));
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), kCalRadius + 1.2f, kCalRadius + 1.2f), brush, 1.2f);
        }
        D2D1_COLOR_F colr = Rgba(0.95f, 0.96f, 0.98f, 0.92f);
        int weight = 500;
        if (c.today) {
            colr = Rgba(1.0f, 1.0f, 1.0f, 0.98f);
            weight = 600;
        } else if (!c.inMonth) {
            colr = Rgba(1.0f, 1.0f, 1.0f, 0.30f);
        } else if (c.weekend) {
            colr = Rgba(1.0f, 1.0f, 1.0f, 0.48f);
        }
        text(std::to_wstring(c.day), 12.0f, weight, D2D1::RectF(cx - 14.0f, cy - 12.0f, cx + 14.0f, cy + 12.0f), colr,
             DWRITE_TEXT_ALIGNMENT_CENTER);
        if (c.dot != 0) {
            if (c.dot == 3) {
                brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.95f));
            } else if (c.dot == 2) {
                brush->SetColor(kRed);
            } else {
                brush->SetColor(Rgba(0.70f, 0.71f, 0.75f, 0.75f));
            }
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 13.6f), 1.3f, 1.3f), brush);
        }
    }

    // ---------------- 底部系统性能实时数据 ----------------
    brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.07f));
    dc->DrawLine(D2D1::Point2F(28.0f, 213.0f), D2D1::Point2F(W - 28.0f, 213.0f), brush, 1.0f);
    text(perfLine_, 10.0f, 400, D2D1::RectF(20.0f, 214.5f, W - 20.0f, 230.5f), Rgba(0.62f, 0.63f, 0.68f, 0.72f),
         DWRITE_TEXT_ALIGNMENT_CENTER);
}

void IslandWindow::Render() {
    if (!renderer_ || !surface_.valid() || !textReady_) return;
    if (!surface_.BeginDraw()) return;
    ID2D1DeviceContext* dc = surface_.dc();
    const float s = DpiScale();
    const float W = LogicalWidth(state_);
    const float H = LogicalHeight(state_);
    dc->SetTransform(D2D1::Matrix3x2F::Scale(s, s));

    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(Rgba(1.0f, 1.0f, 1.0f, 1.0f), brush.Put()))) {
        surface_.EndDraw();
        return;
    }

    if (state_ == State::Expanded) {
        EnsureCoverBitmap(dc);
        DrawExpanded(dc, W, H, brush.Get());
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        if (!surface_.EndDraw()) return;
        renderer_->Commit();
        return;
    }

    // 胶囊背景（透明度由桌面美化逐项设置：0 不画背景只留内容，100 完全不透明）
    const float bgFactor = SurfaceOpacityFactor(style_.opacity);
    if (bgFactor > 0.0f) {
        const float radius = (H - 1.0f) * 0.5f;
        const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, W - 0.5f, H - 0.5f), radius, radius);
        brush->SetColor(Rgba(0.07f, 0.08f, 0.11f, bgFactor));
        dc->FillRoundedRectangle(&body, brush.Get());
        brush->SetColor(Rgba(1.0f, 1.0f, 1.0f, 0.16f * bgFactor));
        dc->DrawRoundedRectangle(&body, brush.Get(), 1.0f);
    }

    auto text = [&](const std::wstring& str, float size, int weight, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color,
                    DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING) {
        IDWriteTextFormat* fmt = text_.Format(size, weight, align);
        text_.Draw(dc, str, rect, fmt, color);
    };

    if (state_ == State::Sliver) {
        // 左：时间；右：音乐跳动条（播放时起伏，暂停/未播放时低幅度静止）
        text(clockText_, 15.0f, 600, D2D1::RectF(22.0f, 0.0f, 112.0f, H), Rgba(0.96f, 0.97f, 1.0f, 0.96f));
        const bool playing = MediaPlaying();
        constexpr int kBars = 5;
        const float barW = 3.2f;
        const float barGap = 3.4f;
        const float totalW = kBars * barW + (kBars - 1) * barGap;
        const float barsX = W - 16.0f - totalW;
        const float midY = H * 0.5f;
        static const float kIdle[kBars] = {4.0f, 7.0f, 5.0f, 8.0f, 4.5f};
        for (int i = 0; i < kBars; ++i) {
            float h = kIdle[i];
            if (playing) {
                const float phase = barsPhase_ * (0.85f + 0.09f * i) + i * 1.37f;
                const float wave = 0.5f + 0.5f * std::sin(phase);
                const float wave2 = 0.5f + 0.5f * std::sin(phase * 1.7f + i * 0.6f);
                h = 4.0f + 10.0f * (0.35f + 0.65f * (wave * 0.7f + wave2 * 0.3f));
            }
            const float x = barsX + i * (barW + barGap);
            const D2D1_ROUNDED_RECT bar = D2D1::RoundedRect(D2D1::RectF(x, midY - h * 0.5f, x + barW, midY + h * 0.5f), 1.6f, 1.6f);
            brush->SetColor(playing ? Rgba(0.52f, 0.53f, 1.0f, 0.96f) : Rgba(1.0f, 1.0f, 1.0f, 0.34f));
            dc->FillRoundedRectangle(&bar, brush.Get());
        }
    } else {
        // Capsule
        text(clockText_, 21.0f, 600, D2D1::RectF(18.0f, 3.0f, 150.0f, 33.0f), Rgba(0.96f, 0.97f, 1.0f, 0.96f));
        text(dateText_, 10.5f, 400, D2D1::RectF(18.0f, 31.0f, 160.0f, 50.0f), Rgba(1.0f, 1.0f, 1.0f, 0.68f));
        if (mediaState_.present) {
            brush->SetColor(mediaState_.playing ? Rgba(0.32f, 0.86f, 0.50f, 0.95f) : Rgba(1.0f, 1.0f, 1.0f, 0.45f));
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(158.0f, 28.0f), 3.2f, 3.2f), brush.Get());
            text(mediaState_.title, 13.5f, 600, D2D1::RectF(170.0f, 7.0f, W - 18.0f, 28.0f),
                 Rgba(0.96f, 0.97f, 1.0f, 0.95f));
            text(mediaState_.artist.empty() ? mediaState_.app : mediaState_.artist, 10.5f, 400,
                 D2D1::RectF(170.0f, 28.0f, W - 18.0f, 47.0f), Rgba(1.0f, 1.0f, 1.0f, 0.66f));
        }
    }

    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!surface_.EndDraw()) return;
    renderer_->Commit();
}

LRESULT CALLBACK IslandWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    IslandWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<IslandWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<IslandWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT IslandWindow::Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case kMsgMedia: {
            const MediaState next = media_.TakeState();
            const bool wasPlaying = MediaPlaying();
            mediaState_ = next;
            if (visible_ && renderer_) {
                if (MediaPlaying()) {
                    // 有音乐播放：活动状态，取消缩回并滑出；播放条开始跳动
                    CancelTuck();
                    if (state_ == State::Sliver) StartSlide(false);
                } else {
                    // 暂停/停止：滑出状态下停留片刻后缩回上沿
                    if (state_ == State::Sliver && !trackingMouse_) ScheduleTuck(kTuckDelayMs);
                }
                if (wasPlaying != MediaPlaying() || state_ == State::Sliver) UpdateBarsTimer();
                Render();
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == kTimerClock) {
                UpdateClockAndStats(false);
                return 0;
            }
            if (wp == kTimerCollapse) {
                collapseTimer_ = 0;
                KillTimer(hwnd, kTimerCollapse);
                if (state_ == State::Capsule || state_ == State::Expanded) {
                    if (CursorInHoverZone()) {
                        // 指针还在展开面板/上沿细边范围内：保持展开，稍后再查
                        StartCollapse(80);
                    } else {
                        CollapseFromExpanded();
                    }
                }
                return 0;
            }
            if (wp == kTimerTuck) {
                tuckTimer_ = 0;
                KillTimer(hwnd, kTimerTuck);
                if (state_ == State::Sliver && !trackingMouse_ && !MediaPlaying() && slide_ < 0.999f) StartSlide(true);
                return 0;
            }
            if (wp == kTimerSlide) {
                const ULONGLONG now = static_cast<ULONGLONG>(SteadyNowMs());
                const float dt = static_cast<float>(now > lastSlideTickMs_ ? now - lastSlideTickMs_ : 0);
                lastSlideTickMs_ = now;
                const float step = dt / static_cast<float>(kSlideDurationMs);
                if (slide_ < slideTarget_) slide_ = std::min(slideTarget_, slide_ + step);
                else slide_ = std::max(slideTarget_, slide_ - step);
                if (slide_ == slideTarget_) {
                    KillTimer(hwnd, kTimerSlide);
                    slideTimer_ = 0;
                    UpdateBarsTimer();
                }
                ApplyGeometry();
                if (slide_ < 0.999f) Render();
                return 0;
            }
            if (wp == kTimerBars) {
                barsPhase_ += 0.62f;
                if (barsPhase_ > 1000.0f) barsPhase_ = 0.0f;
                if (state_ == State::Sliver && visible_ && renderer_) Render();
                return 0;
            }
            break;
        case WM_MOUSEMOVE: {
            if (!trackingMouse_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                trackingMouse_ = true;
            }
            CancelCollapse();
            CancelTuck();
            // 悬停直接展开为完整面板（不再经过中间胶囊），鼠标离开即收回
            if (state_ == State::Sliver) {
                SetState(State::Expanded);
                UpdateClockAndStats(true);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            trackingMouse_ = false;
            if (state_ == State::Capsule || state_ == State::Expanded) {
                StartCollapse(220);
            }
            return 0;
        case WM_LBUTTONUP: {
            const float s = DpiScale();
            const float lx = static_cast<float>(GET_X_LPARAM(lp)) / s;
            const float ly = static_cast<float>(GET_Y_LPARAM(lp)) / s;
            if (state_ == State::Expanded) {
                const int arrow = HitCalendarArrow(lx, ly);
                if (arrow >= 0) {
                    int y = calYear_;
                    int m = calMonth_;
                    if (arrow == 0) {
                        if (--m < 1) {
                            m = 12;
                            --y;
                        }
                    } else {
                        if (++m > 12) {
                            m = 1;
                            ++y;
                        }
                    }
                    if (y >= 1900 && y <= 2100) {
                        calYear_ = y;
                        calMonth_ = m;
                        BuildCalendar();
                        log::Line(L"Island: calendar -> %ls %ls", yearTitle_.c_str(), monthTitle_.c_str());
                        Render();
                    }
                    return 0;
                }
                int which = -1;
                if (HitMediaButton(lx, ly, &which)) {
                    MediaCommand cmd = MediaCommand::PlayPause;
                    if (which == 0) cmd = MediaCommand::Previous;
                    if (which == 2) cmd = MediaCommand::Next;
                    log::Line(L"Island: media button %d", which);
                    media_.Command(cmd);
                }
                // 展开态由悬停驱动：点击面板空白处不再收起，鼠标离开即收回
                return 0;
            }
            CancelCollapse();
            SetState(State::Expanded);
            UpdateClockAndStats(true);
            return 0;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            const float s = DpiScale();
            const float lx = static_cast<float>(pt.x) / s;
            const float ly = static_cast<float>(pt.y) / s;
            const float W = LogicalWidth(state_);
            const float H = LogicalHeight(state_);
            const float r = state_ == State::Expanded ? kPanelRadius : H * 0.5f;
            bool inside = lx >= 0.0f && lx <= W && ly >= 0.0f && ly <= H;
            if (inside) {
                const float cx = std::clamp(lx, r, W - r);
                const float cy = std::clamp(ly, r, H - r);
                const float dx = lx - cx;
                const float dy = ly - cy;
                if (dx * dx + dy * dy > r * r) inside = false;
            }
            return inside ? HTCLIENT : HTTRANSPARENT;
        }
        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wp) ? HIWORD(wp) : LOWORD(wp);
            if (newDpi && newDpi != dpi_) {
                dpi_ = newDpi;
                log::Line(L"Island: dpi -> %u (scale %.2f)", dpi_, DpiScale());
            }
            if (visible_ && renderer_) {
                ApplyGeometry();
                Render();
            }
            return 0;
        }
        case WM_DISPLAYCHANGE:
            ResolveMonitor(true);
            if (visible_ && renderer_) {
                ApplyGeometry();
                Render();
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace xs
