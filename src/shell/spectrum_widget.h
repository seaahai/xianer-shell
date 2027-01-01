#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <string>

#include "core/renderer.h"
#include "core/surface.h"
#include "platform/monitor.h"
#include "services/settings.h"
#include "services/spectrum.h"

namespace xs {

// 桌面组件：音频频谱。独立的小型桌面窗口（100% 尺寸 560x185 逻辑像素，可缩放 40%..300%），
// 样式与旧版桌面频谱一致：86 根彩虹 LED 柱（左粉 → 紫 → 蓝 → 青 → 绿 → 黄 → 右橙，柱面有
// 8px 间距的暗缝格纹、顶部 3px 高亮、静音时是一条 3px 细虚线）+ 基线下方 5px 起的渐隐倒影；
// 默认背景完全透明（只画频谱与倒影，没有面板底色；设置里可加背景不透明度）。
// 默认位于灵动岛下方居中，跟随灵动岛所在显示器；普通层叠顺序（会被后来的窗口盖住），不抢焦点。
// 交互：左键拖动移动、滚轮缩放（以中心为锚点）、右下角拖动等比缩放、右键菜单由 App 弹出。
// 隐藏时停止频谱采集线程并释放渲染器。
class SpectrumWidget {
public:
    explicit SpectrumWidget(HINSTANCE hinst);
    ~SpectrumWidget();

    SpectrumWidget(const SpectrumWidget&) = delete;
    SpectrumWidget& operator=(const SpectrumWidget&) = delete;

    bool Create();
    void SetMonitor(const std::wstring& device);
    void SetStyle(const SpectrumWidgetSettings& style);
    const SpectrumWidgetSettings& style() const noexcept { return style_; }
    void Show();
    void Hide();
    bool visible() const noexcept { return visible_; }

    // 用户拖动/滚轮/右下角缩放后回调（style_ 已更新，App 负责保存到设置）
    void SetStyleChangedHandler(std::function<void(const SpectrumWidgetSettings&)> handler) {
        styleChanged_ = std::move(handler);
    }
    // 右键弹起：回调屏幕坐标，由 App 弹出菜单
    void SetContextMenuHandler(std::function<void(POINT)> handler) { contextMenu_ = std::move(handler); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureRenderer();
    void ReleaseRenderer();
    void ResolveMonitor(bool logChange);
    void ApplyGeometry();
    RECT MonitorRect() const;
    void SyncOffsetsFromWindow();
    void NotifyStyleChanged(const wchar_t* what);
    void AdjustScale(int deltaPercent);
    bool InCornerResizeZone(POINT clientPt) const;
    float DpiScale() const;
    float Zoom() const;
    float LogicalWidth() const;
    float LogicalHeight() const;
    void Render();
    void DrawSpectrum(ID2D1DeviceContext* dc, float W, float H);

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    MonitorInfo monitor_;
    std::wstring monitorDevice_;
    SpectrumWidgetSettings style_;
    UINT dpi_ = 96;
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;
    bool visible_ = false;
    SpectrumCapture spectrum_;
    float cur_[kSpectrumBands]{};  // 显示层平滑后的柱高（0..1）

    std::function<void(const SpectrumWidgetSettings&)> styleChanged_;
    std::function<void(POINT)> contextMenu_;

    bool dragging_ = false;
    bool resizing_ = false;
    POINT dragStartCursor_{};
    SpectrumWidgetSettings dragStartStyle_{};
    bool trackingMouse_ = false;
};

}  // namespace xs
