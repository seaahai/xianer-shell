#include "platform/monitor.h"

#include <shellscalingapi.h>
#include <wchar.h>

#include <algorithm>
#include <cmath>

namespace xs {
namespace {

// 显示器信息 + 有效 DPI；任何一步失败都退回按系统 DC 的 DPI（或 96）。
MonitorInfo InfoFromHandle(HMONITOR mon) {
    MonitorInfo info;
    info.handle = mon;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, reinterpret_cast<MONITORINFO*>(&mi))) {
        info.bounds = mi.rcMonitor;
        info.work = mi.rcWork;
        info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        info.device = mi.szDevice;
    } else {
        info.bounds = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        info.work = info.bounds;
        info.primary = true;
    }

    UINT dx = 96;
    UINT dy = 96;
    if (mon && SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy)) && dx >= 48) {
        info.dpiX = dx;
        info.dpiY = dy >= 48 ? dy : dx;
    } else {
        HDC hdc = GetDC(nullptr);
        if (hdc) {
            const int dpi = GetDeviceCaps(hdc, LOGPIXELSX);
            ReleaseDC(nullptr, hdc);
            if (dpi >= 48) info.dpiX = info.dpiY = static_cast<UINT>(dpi);
        }
    }
    if (info.dpiY < 48) info.dpiY = info.dpiX;
    return info;
}

BOOL CALLBACK EnumProc(HMONITOR mon, HDC, LPRECT, LPARAM lp) {
    auto* out = reinterpret_cast<std::vector<MonitorInfo>*>(lp);
    out->push_back(InfoFromHandle(mon));
    return TRUE;
}

}  // namespace

std::vector<MonitorInfo> EnumerateMonitors() {
    std::vector<MonitorInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, &EnumProc, reinterpret_cast<LPARAM>(&out));
    if (out.empty()) out.push_back(PrimaryMonitor());
    std::sort(out.begin(), out.end(), [](const MonitorInfo& a, const MonitorInfo& b) {
        if (a.bounds.left != b.bounds.left) return a.bounds.left < b.bounds.left;
        if (a.bounds.top != b.bounds.top) return a.bounds.top < b.bounds.top;
        return a.device < b.device;
    });
    return out;
}

MonitorInfo PrimaryMonitor() {
    return InfoFromHandle(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));
}

MonitorInfo MonitorForPoint(POINT pt) {
    return InfoFromHandle(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST));
}

MonitorInfo MonitorForRect(const RECT& rc) {
    RECT copy = rc;
    return InfoFromHandle(MonitorFromRect(&copy, MONITOR_DEFAULTTONEAREST));
}

MonitorInfo MonitorForWindow(HWND hwnd) {
    if (!hwnd) return PrimaryMonitor();
    return InfoFromHandle(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
}

MonitorInfo FindMonitor(const std::wstring& device, bool* found) {
    if (device.empty()) {
        if (found) *found = true;
        return PrimaryMonitor();
    }
    const std::vector<MonitorInfo> mons = EnumerateMonitors();
    for (const MonitorInfo& m : mons) {
        if (_wcsicmp(m.device.c_str(), device.c_str()) == 0) {
            if (found) *found = true;
            return m;
        }
    }
    if (found) *found = false;
    return PrimaryMonitor();
}

std::wstring MonitorLabel(const MonitorInfo& info, size_t index) {
    const int w = RectWidth(info.bounds);
    const int h = RectHeight(info.bounds);
    const int pct = static_cast<int>(std::lround(UiScaleForDpi(info.dpiX) * 100.0f));
    wchar_t buf[96]{};
    swprintf_s(buf, L"显示器 %zu · %d×%d · %d%%%ls", index + 1, w, h, pct, info.primary ? L" · 主显示器" : L"");
    return buf;
}

}  // namespace xs
