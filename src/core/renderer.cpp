#include "core/renderer.h"

#include <d2d1_1helper.h>

#include <iterator>

#include "platform/log.h"

namespace xs {
namespace {

D2D1_BITMAP_PROPERTIES1 TargetBitmapProps() {
    return D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
}

}  // namespace

Renderer::~Renderer() {
    for (auto& e : targets_) e.bitmap.Reset();
    brush_.Reset();
    dc_.Reset();
    root_.Reset();
    target_.Reset();
    dcomp_.Reset();
    swap_.Reset();
    d2dDevice_.Reset();
    d2dFactory_.Reset();
    dxgiDevice_.Reset();
    d3dCtx_.Reset();
    d3d_.Reset();
}

bool Renderer::Init(HWND hwnd) {
    hwnd_ = hwnd;
    dpi_ = GetDpiForWindow(hwnd);
    if (dpi_ == 0) dpi_ = 96;

    if (!CreateDevice()) return false;
    if (!CreateComposition(hwnd)) return false;
    return true;
}

bool Renderer::CreateDevice() {
    static const D3D_FEATURE_LEVEL kLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0,
    };

    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, kLevels,
                                   static_cast<UINT>(std::size(kLevels)), D3D11_SDK_VERSION,
                                   d3d_.Put(), &level, d3dCtx_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: hardware device failed (0x%08X), falling back to WARP", hr);
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, kLevels,
                               static_cast<UINT>(std::size(kLevels)), D3D11_SDK_VERSION,
                               d3d_.Put(), &level, d3dCtx_.Put());
        if (FAILED(hr)) {
            log::Line(L"Renderer: D3D11CreateDevice failed (0x%08X)", hr);
            return false;
        }
    }

    hr = d3d_->QueryInterface(IID_PPV_ARGS(dxgiDevice_.Put()));
    if (FAILED(hr)) {
        log::Line(L"Renderer: QI IDXGIDevice failed (0x%08X)", hr);
        return false;
    }

    D2D1_FACTORY_OPTIONS options{};
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                           d2dFactory_.PutVoid());
    if (FAILED(hr)) {
        log::Line(L"Renderer: D2D1CreateFactory failed (0x%08X)", hr);
        return false;
    }

    hr = d2dFactory_->CreateDevice(dxgiDevice_.Get(), d2dDevice_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateDevice(D2D) failed (0x%08X)", hr);
        return false;
    }

    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateDeviceContext failed (0x%08X)", hr);
        return false;
    }
    return true;
}

bool Renderer::CreateComposition(HWND hwnd) {
    HRESULT hr = DCompositionCreateDevice(dxgiDevice_.Get(), IID_PPV_ARGS(dcomp_.Put()));
    if (FAILED(hr)) {
        log::Line(L"Renderer: DCompositionCreateDevice failed (0x%08X)", hr);
        return false;
    }
    hr = dcomp_->CreateTargetForHwnd(hwnd, TRUE, target_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateTargetForHwnd failed (0x%08X)", hr);
        return false;
    }
    hr = dcomp_->CreateVisual(root_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateVisual failed (0x%08X)", hr);
        return false;
    }
    hr = target_->SetRoot(root_.Get());
    if (FAILED(hr)) {
        log::Line(L"Renderer: SetRoot failed (0x%08X)", hr);
        return false;
    }
    return true;
}

bool Renderer::CreateSwapChain(UINT width, UINT height) {
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice_->GetAdapter(adapter.Put()))) {
        log::Line(L"Renderer: GetAdapter failed");
        return false;
    }
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(factory.Put())))) {
        log::Line(L"Renderer: GetParent(IDXGIFactory2) failed");
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    HRESULT hr = factory->CreateSwapChainForComposition(d3d_.Get(), &desc, nullptr, swap_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateSwapChainForComposition failed (0x%08X)", hr);
        return false;
    }

    hr = root_->SetContent(swap_.Get());
    if (FAILED(hr)) {
        log::Line(L"Renderer: SetContent failed (0x%08X)", hr);
        return false;
    }
    hr = dcomp_->Commit();
    if (FAILED(hr)) {
        log::Line(L"Renderer: Commit failed (0x%08X)", hr);
        return false;
    }
    return true;
}

bool Renderer::Resize(UINT width, UINT height) {
    if (width == 0 || height == 0) return false;
    if (width == width_ && height == height_ && swap_) return true;

    const UINT dpi = GetDpiForWindow(hwnd_);
    if (dpi != 0) dpi_ = dpi;

    if (!swap_) {
        if (!CreateSwapChain(width, height)) return false;
        width_ = width;
        height_ = height;
        return true;
    }

    for (auto& e : targets_) {
        e.bitmap.Reset();
        e.surface = nullptr;
    }
    HRESULT hr = swap_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) {
        log::Line(L"Renderer: ResizeBuffers failed (0x%08X)", hr);
        return false;
    }
    width_ = width;
    height_ = height;
    return true;
}

ID2D1Bitmap1* Renderer::GetTargetForCurrentBuffer() {
    ComPtr<IDXGISurface> surface;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(surface.Put())))) return nullptr;

    for (auto& e : targets_) {
        if (e.surface == surface.Get() && e.bitmap) return e.bitmap.Get();
    }

    auto& entry = targets_[nextTarget_];
    nextTarget_ ^= 1;
    entry.bitmap.Reset();
    entry.surface = surface.Get();

    const D2D1_BITMAP_PROPERTIES1 props = TargetBitmapProps();
    if (FAILED(dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, entry.bitmap.Put()))) {
        entry.surface = nullptr;
        log::Line(L"Renderer: CreateBitmapFromDxgiSurface failed");
        return nullptr;
    }
    return entry.bitmap.Get();
}

bool Renderer::Render() {
    if (!swap_ || width_ == 0 || height_ == 0) return false;

    ID2D1Bitmap1* target = GetTargetForCurrentBuffer();
    if (!target) return false;

    if (!brush_) {
        if (FAILED(dc_->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f), brush_.Put()))) return false;
    }

    dc_->SetTarget(target);
    dc_->BeginDraw();
    dc_->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));

    const float w = static_cast<float>(width_);
    const float h = static_cast<float>(height_);
    const float stroke = 1.0f;
    const float radius = (h - stroke) * 0.5f;

    // 深色玻璃胶囊底
    const D2D1_ROUNDED_RECT body = D2D1::RoundedRect(
        D2D1::RectF(stroke * 0.5f, stroke * 0.5f, w - stroke * 0.5f, h - stroke * 0.5f), radius, radius);
    brush_->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.66f));
    dc_->FillRoundedRectangle(&body, brush_.Get());
    brush_->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
    dc_->DrawRoundedRectangle(&body, brush_.Get(), stroke);

    // 5 个图标占位块（M2 换成真实图标）
    const int count = 5;
    const float size = h * 0.50f;
    const float gap = (w - static_cast<float>(count) * size) / static_cast<float>(count + 1);
    for (int i = 0; i < count; ++i) {
        const float x = gap + static_cast<float>(i) * (size + gap);
        const float y = (h - size) * 0.5f;
        const float r = size * 0.28f;
        const D2D1_ROUNDED_RECT tile = D2D1::RoundedRect(D2D1::RectF(x, y, x + size, y + size), r, r);
        brush_->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, i == 0 ? 0.32f : 0.16f));
        dc_->FillRoundedRectangle(&tile, brush_.Get());
    }

    const HRESULT hr = dc_->EndDraw();
    dc_->SetTarget(nullptr);
    if (hr == D2DERR_RECREATE_TARGET) {
        for (auto& e : targets_) {
            e.bitmap.Reset();
            e.surface = nullptr;
        }
        brush_.Reset();
        log::Line(L"Renderer: target recreated");
        return false;
    }
    if (FAILED(hr)) {
        log::Line(L"Renderer: EndDraw failed (0x%08X)", hr);
        return false;
    }

    swap_->Present(1, 0);
    return true;
}

}  // namespace xs
