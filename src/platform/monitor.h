#pragma once

#include <windows.h>

#include <cstddef>
#include <string>
#include <vector>

namespace xs {

// 一块活动显示器的物理像素几何与 DPI（进程为 PerMonitorV2，坐标不做虚拟化）。
struct MonitorInfo {
    HMONITOR handle = nullptr;
    RECT bounds{};        // 整块屏幕（物理像素）
    RECT work{};          // 工作区：扣掉任务栏与 AppBar 后的可用区域（物理像素）
    UINT dpiX = 96;
    UINT dpiY = 96;
    bool primary = false;
    std::wstring device;  // 设备名，例如 \\.\DISPLAY1
};

inline int RectWidth(const RECT& r) { return static_cast<int>(r.right - r.left); }
inline int RectHeight(const RECT& r) { return static_cast<int>(r.bottom - r.top); }

// 由 DPI 得到界面缩放（96 DPI = 1.0）。
inline float UiScaleForDpi(UINT dpi) { return dpi ? static_cast<float>(dpi) / 96.0f : 1.0f; }

// 面板 / 启动台这类固定逻辑尺寸的窗口在目标显示器上的实际缩放：
// 取显示器 DPI 缩放与「工作区放得下」两者的较小值，避免高 DPI 小屏（例如 1080p @ 150%）窗口超出屏幕。
// 结果限制在 [0.25, 8]；工作区尺寸非法时不做适配。
inline float UiFitScale(UINT dpi, int workW, int workH, float logicalW, float logicalH) {
    float s = UiScaleForDpi(dpi);
    if (workW > 0 && logicalW > 0.0f) {
        const float fit = static_cast<float>(workW) / logicalW;
        if (fit < s) s = fit;
    }
    if (workH > 0 && logicalH > 0.0f) {
        const float fit = static_cast<float>(workH) / logicalH;
        if (fit < s) s = fit;
    }
    if (s < 0.25f) s = 0.25f;
    if (s > 8.0f) s = 8.0f;
    return s;
}

// 把 w×h 的窗口在工作区里居中；窗口比工作区大时左上角贴住工作区左上角。
inline RECT CenterRectIn(const RECT& work, int w, int h) {
    const int ww = RectWidth(work);
    const int wh = RectHeight(work);
    const int x = w >= ww ? work.left : work.left + (ww - w) / 2;
    const int y = h >= wh ? work.top : work.top + (wh - h) / 2;
    return RECT{x, y, x + w, y + h};
}

// 保持尺寸不变，把矩形挪进工作区（水平、垂直各自收拢）；比工作区还大时贴左上角。
inline RECT ClampRectIn(const RECT& rc, const RECT& work) {
    RECT out = rc;
    const int w = RectWidth(rc);
    const int h = RectHeight(rc);
    const int ww = RectWidth(work);
    const int wh = RectHeight(work);
    if (w >= ww) {
        out.left = work.left;
    } else if (out.left < work.left) {
        out.left = work.left;
    } else if (out.left + w > work.right) {
        out.left = work.right - w;
    }
    if (h >= wh) {
        out.top = work.top;
    } else if (out.top < work.top) {
        out.top = work.top;
    } else if (out.top + h > work.bottom) {
        out.top = work.bottom - h;
    }
    out.right = out.left + w;
    out.bottom = out.top + h;
    return out;
}

// 枚举所有活动显示器，按物理位置从左到右、从上到下排序（主显示器不强制排第一，位置更符合直觉）。
// 保证至少返回一块（枚举失败时回落到主显示器）。
std::vector<MonitorInfo> EnumerateMonitors();

// 主显示器；拿不到时回落到虚拟屏幕范围 + 96 DPI。
MonitorInfo PrimaryMonitor();

// 离给定点 / 矩形 / 窗口最近（或包含它）的显示器；失败回落到主显示器。
MonitorInfo MonitorForPoint(POINT pt);
MonitorInfo MonitorForRect(const RECT& rc);
MonitorInfo MonitorForWindow(HWND hwnd);

// 按设备名查找（不区分大小写）。device 为空表示主显示器；找不到时返回主显示器并置 found=false。
MonitorInfo FindMonitor(const std::wstring& device, bool* found = nullptr);

// 托盘菜单里的显示器条目，例如「显示器 1 · 3840×2160 · 150% · 主显示器」。
std::wstring MonitorLabel(const MonitorInfo& info, size_t index);

}  // namespace xs
