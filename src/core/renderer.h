#pragma once

#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>

#include "core/com_ptr.h"

namespace xs {

// GPU 合成渲染器：D3D11 设备 + Direct2D 设备上下文 + DirectComposition 视觉树。
// 只负责把一帧画进 composition swap chain 并提交，不做任何动画调度。
// 约定：只能在 UI 线程调用。
class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool Init(HWND hwnd);
    bool Resize(UINT width, UINT height);
    bool Render();

    UINT width() const noexcept { return width_; }
    UINT height() const noexcept { return height_; }

private:
    bool CreateDevice();
    bool CreateComposition(HWND hwnd);
    bool CreateSwapChain(UINT width, UINT height);
    ID2D1Bitmap1* GetTargetForCurrentBuffer();

    HWND hwnd_ = nullptr;

    ComPtr<ID3D11Device> d3d_;
    ComPtr<ID3D11DeviceContext> d3dCtx_;
    ComPtr<IDXGIDevice> dxgiDevice_;
    ComPtr<IDXGISwapChain1> swap_;

    ComPtr<ID2D1Factory1> d2dFactory_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<ID2D1SolidColorBrush> brush_;

    ComPtr<IDCompositionDevice> dcomp_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> root_;

    // flip 模型下 BackBuffer 会在多个纹理之间轮转，按 surface 指针缓存对应的 D2D 目标位图。
    struct TargetEntry {
        IDXGISurface* surface = nullptr;
        ComPtr<ID2D1Bitmap1> bitmap;
    };
    TargetEntry targets_[2];
    int nextTarget_ = 0;

    UINT width_ = 0;
    UINT height_ = 0;
    UINT dpi_ = 96;
};

}  // namespace xs
