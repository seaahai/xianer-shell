#pragma once

#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>

#include "core/com_ptr.h"

namespace xs {

// GPU 合成引擎：D3D11 设备 + Direct2D 设备上下文 + DirectComposition 根视觉。
// 只负责设备、资源和视觉树基础设施；具体每个 Surface 的绘制在 core/surface.h。
// 约定：只能在 UI 线程调用。
class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool Init(HWND hwnd);

    ID3D11Device* d3d() const noexcept { return d3d_.Get(); }
    ID2D1DeviceContext* dc() const noexcept { return dc_.Get(); }
    IDCompositionDevice* dcomp() const noexcept { return dcomp_.Get(); }
    IDCompositionVisual* root() const noexcept { return root_.Get(); }

    // 创建预乘 alpha 的 composition swap chain 与对应视觉（已挂到 root 的最上层，需调用方 Commit）。
    bool CreateSurface(UINT width, UINT height, ComPtr<IDXGISwapChain1>& outSwap,
                       ComPtr<IDCompositionVisual>& outVisual);
    // 取当前 back buffer 对应的 D2D 目标位图（TARGET | CANNOT_DRAW）。
    bool CreateBackBufferTarget(IDXGISwapChain1* swap, ComPtr<ID2D1Bitmap1>& outBitmap);
    bool Commit();

private:
    bool CreateDevice();
    bool CreateComposition(HWND hwnd);

    HWND hwnd_ = nullptr;

    ComPtr<ID3D11Device> d3d_;
    ComPtr<ID3D11DeviceContext> d3dCtx_;
    ComPtr<IDXGIDevice> dxgiDevice_;
    ComPtr<IDXGIFactory2> factory_;

    ComPtr<ID2D1Factory1> d2dFactory_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<ID2D1DeviceContext> dc_;

    ComPtr<IDCompositionDevice> dcomp_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> root_;
};

}  // namespace xs
