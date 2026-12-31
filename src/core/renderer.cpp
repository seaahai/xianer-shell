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
    root_.Reset();
    target_.Reset();
    dcomp_.Reset();
    dc_.Reset();
    d2dDevice_.Reset();
    d2dFactory_.Reset();
    factory_.Reset();
    dxgiDevice_.Reset();
    d3dCtx_.Reset();
    d3d_.Reset();
}

bool Renderer::Init(HWND hwnd) {
    hwnd_ = hwnd;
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

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice_->GetAdapter(adapter.Put())) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(factory_.Put())))) {
        log::Line(L"Renderer: GetParent(IDXGIFactory2) failed");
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

bool Renderer::CreateSurface(UINT width, UINT height, ComPtr<IDXGISwapChain1>& outSwap,
                             ComPtr<IDCompositionVisual>& outVisual) {
    if (!factory_ || !dcomp_ || !root_) return false;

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

    HRESULT hr = factory_->CreateSwapChainForComposition(d3d_.Get(), &desc, nullptr, outSwap.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateSwapChainForComposition(%ux%u) failed (0x%08X)", width, height, hr);
        return false;
    }

    hr = dcomp_->CreateVisual(outVisual.Put());
    if (FAILED(hr)) {
        outSwap.Reset();
        return false;
    }
    hr = outVisual->SetContent(outSwap.Get());
    if (FAILED(hr)) {
        outVisual.Reset();
        outSwap.Reset();
        return false;
    }
    hr = root_->AddVisual(outVisual.Get(), TRUE, nullptr);
    if (FAILED(hr)) {
        outVisual.Reset();
        outSwap.Reset();
        return false;
    }
    return true;
}

bool Renderer::CreateBackBufferTarget(IDXGISwapChain1* swap, ComPtr<ID2D1Bitmap1>& outBitmap) {
    ComPtr<IDXGISurface> surface;
    HRESULT hr = swap->GetBuffer(0, IID_PPV_ARGS(surface.Put()));
    if (FAILED(hr)) return false;
    const D2D1_BITMAP_PROPERTIES1 props = TargetBitmapProps();
    hr = dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, outBitmap.Put());
    return SUCCEEDED(hr);
}

bool Renderer::Commit() {
    if (!dcomp_) return false;
    return SUCCEEDED(dcomp_->Commit());
}

}  // namespace xs
