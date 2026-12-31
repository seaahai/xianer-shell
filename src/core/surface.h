#pragma once

#include <windows.h>

#include <d2d1_1.h>
#include <dcomp.h>
#include <dxgi1_2.h>

#include "core/com_ptr.h"

namespace xs {

class Renderer;

// 一块独立的 GPU 表面：composition swap chain + 挂在 root 下的视觉。
// 每个视觉的位移/缩放由调用方通过 visual()->SetTransform 控制，改动只走合成器，
// 不触发重新光栅化。
class Surface {
public:
    Surface() = default;
    ~Surface();

    Surface(const Surface&) = delete;
    Surface& operator=(const Surface&) = delete;
    Surface(Surface&& other) noexcept { *this = std::move(other); }
    Surface& operator=(Surface&& other) noexcept;

    bool Create(Renderer& renderer, UINT width, UINT height);
    void Destroy();

    // 准备绘制一帧：绑定目标位图、清空为全透明。返回 false 表示不可绘制。
    bool BeginDraw();
    ID2D1DeviceContext* dc() const noexcept;
    // 结束绘制并 Present。
    bool EndDraw();

    IDCompositionVisual* visual() const noexcept { return visual_.Get(); }
    UINT width() const noexcept { return width_; }
    UINT height() const noexcept { return height_; }
    bool valid() const noexcept { return visual_.Get() != nullptr; }

private:
    Renderer* renderer_ = nullptr;
    ComPtr<IDXGISwapChain1> swap_;
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<ID2D1Bitmap1> target_;
    UINT width_ = 0;
    UINT height_ = 0;
};

}  // namespace xs
