#pragma once

#include <windows.h>

#include <memory>
#include <string>

#include "core/renderer.h"
#include "core/surface.h"
#include "platform/monitor.h"
#include "services/spectrum.h"

namespace xs {

// 桌面组件：音频频谱。独立的小型桌面窗口（320x96 逻辑像素），圆角深色面板里 20 根频谱柱，
// 位于灵动岛下方居中（跟随灵动岛所在显示器）。不抢焦点、鼠标穿透、普通层叠顺序（会被后来的窗口盖住）。
// 隐藏时停止频谱采集线程并释放渲染器。
class SpectrumWidget {
public:
    explicit SpectrumWidget(HINSTANCE hinst);
    ~SpectrumWidget();

    SpectrumWidget(const SpectrumWidget&) = delete;
    SpectrumWidget& operator=(const SpectrumWidget&) = delete;

    bool Create();
    void SetMonitor(const std::wstring& device);
    void Show();
    void Hide();
    bool visible() const noexcept { return visible_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureRenderer();
    void ReleaseRenderer();
    void ResolveMonitor(bool logChange);
    void ApplyGeometry();
    float DpiScale() const;
    void Render();

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    MonitorInfo monitor_;
    std::wstring monitorDevice_;
    UINT dpi_ = 96;
    std::unique_ptr<Renderer> renderer_;
    Surface surface_;
    bool visible_ = false;
    SpectrumCapture spectrum_;
    float bands_[kSpectrumBands]{};
    float drawnBands_[kSpectrumBands]{};
};

}  // namespace xs
