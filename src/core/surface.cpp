#include "core/surface.h"

#include <d2d1_1helper.h>

#include "core/renderer.h"
#include "platform/log.h"

namespace xs {

Surface::~Surface() { Destroy(); }

Surface& Surface::operator=(Surface&& other) noexcept {
    if (this != &other) {
        Destroy();
        renderer_ = other.renderer_;
        swap_ = std::move(other.swap_);
        visual_ = std::move(other.visual_);
        target_ = std::move(other.target_);
        width_ = other.width_;
        height_ = other.height_;
        other.renderer_ = nullptr;
        other.width_ = 0;
        other.height_ = 0;
    }
    return *this;
}

bool Surface::Create(Renderer& renderer, UINT width, UINT height) {
    Destroy();
    if (width == 0 || height == 0) return false;

    renderer_ = &renderer;
    if (!renderer.CreateSurface(width, height, swap_, visual_)) {
        renderer_ = nullptr;
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

void Surface::Destroy() {
    if (visual_) {
        if (renderer_ && renderer_->root()) {
            renderer_->root()->RemoveVisual(visual_.Get());
            renderer_->Commit();
        }
        visual_.Reset();
    }
    target_.Reset();
    swap_.Reset();
    width_ = 0;
    height_ = 0;
    renderer_ = nullptr;
}

bool Surface::BeginDraw() {
    if (!renderer_ || !swap_) return false;
    target_.Reset();
    if (!renderer_->CreateBackBufferTarget(swap_.Get(), target_)) return false;

    ID2D1DeviceContext* d = renderer_->dc();
    d->SetTarget(target_.Get());
    d->BeginDraw();
    d->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    return true;
}

ID2D1DeviceContext* Surface::dc() const noexcept {
    return renderer_ ? renderer_->dc() : nullptr;
}

bool Surface::EndDraw() {
    if (!renderer_ || !swap_) return false;
    ID2D1DeviceContext* d = renderer_->dc();
    const HRESULT hr = d->EndDraw();
    d->SetTarget(nullptr);
    target_.Reset();
    if (hr == D2DERR_RECREATE_TARGET) {
        log::Line(L"Surface: target recreated");
        return false;
    }
    if (FAILED(hr)) {
        log::Line(L"Surface: EndDraw failed (0x%08X)", hr);
        return false;
    }
    return SUCCEEDED(swap_->Present(1, 0));
}

}  // namespace xs
