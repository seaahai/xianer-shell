#pragma once

#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <dcomp.h>

#include "core/com_ptr.h"

namespace xs {

// 渲染基础设施分两层：
//   GpuCore（进程内唯一，首次用到时在 UI 线程惰性创建）—— D3D11 设备、DXGI 工厂、
//   Direct2D 设备与 DirectComposition 设备。它们创建开销最大（驱动分配、着色器缓存、
//   额外的驱动线程），所以 Dock 与面板共用同一份，避免第二个设备把常驻内存抬高。
//   Renderer（每个顶层窗口一个）—— 绑定到该窗口的 DirectComposition 目标/根视觉与
//   自己的 ID2D1DeviceContext。窗口关闭即整体释放，不保留任何 GPU 资源。
//
// 约定：全部在 UI 线程调用。一个 IDCompositionDevice 可以承载多个窗口目标，
// Commit 提交的是整个设备上挂起的变化，对其它窗口无副作用。
class Renderer {
public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // 把本渲染器绑定到 hwnd：建目标、建根视觉并立即提交。
    bool Init(HWND hwnd);

    ID2D1DeviceContext* dc() const noexcept { return dc_.Get(); }
    ID2D1Factory1* d2dFactory() const noexcept;
    IDCompositionVisual* root() const noexcept { return root_.Get(); }

    // 创建预乘 alpha 的 composition swap chain 与对应视觉（已挂到 root 的最上层，需调用方 Commit）。
    bool CreateSurface(UINT width, UINT height, ComPtr<IDXGISwapChain1>& outSwap,
                       ComPtr<IDCompositionVisual>& outVisual);
    // 取当前 back buffer 对应的 D2D 目标位图（TARGET | CANNOT_DRAW）。
    bool CreateBackBufferTarget(IDXGISwapChain1* swap, ComPtr<ID2D1Bitmap1>& outBitmap);
    bool Commit();

private:
    struct Core;

    Core* core_ = nullptr;
    ComPtr<ID2D1DeviceContext> dc_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<IDCompositionVisual> root_;
};

}  // namespace xs
