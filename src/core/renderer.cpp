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

// 进程级共享的 GPU 设备核心。只在 UI 线程访问；首次 Acquire 时创建，进程存活期间不释放
// （Dock 常年持有，设备本身在退出时由系统回收；显式析构反而会和静态对象的销毁顺序纠缠）。
struct Renderer::Core {
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> d3dCtx;
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<IDCompositionDevice> dcomp;
    bool ok = false;

    bool CreateDevice() {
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
                                       d3d.Put(), &level, d3dCtx.Put());
        if (FAILED(hr)) {
            log::Line(L"Renderer: hardware device failed (0x%08X), falling back to WARP", hr);
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, kLevels,
                                   static_cast<UINT>(std::size(kLevels)), D3D11_SDK_VERSION,
                                   d3d.Put(), &level, d3dCtx.Put());
            if (FAILED(hr)) {
                log::Line(L"Renderer: D3D11CreateDevice failed (0x%08X)", hr);
                return false;
            }
        }

        hr = d3d->QueryInterface(IID_PPV_ARGS(dxgiDevice.Put()));
        if (FAILED(hr)) {
            log::Line(L"Renderer: QI IDXGIDevice failed (0x%08X)", hr);
            return false;
        }

        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(dxgiDevice->GetAdapter(adapter.Put())) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(factory.Put())))) {
            log::Line(L"Renderer: GetParent(IDXGIFactory2) failed");
            return false;
        }

        D2D1_FACTORY_OPTIONS options{};
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options,
                               d2dFactory.PutVoid());
        if (FAILED(hr)) {
            log::Line(L"Renderer: D2D1CreateFactory failed (0x%08X)", hr);
            return false;
        }

        hr = d2dFactory->CreateDevice(dxgiDevice.Get(), d2dDevice.Put());
        if (FAILED(hr)) {
            log::Line(L"Renderer: CreateDevice(D2D) failed (0x%08X)", hr);
            return false;
        }

        hr = DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(dcomp.Put()));
        if (FAILED(hr)) {
            log::Line(L"Renderer: DCompositionCreateDevice failed (0x%08X)", hr);
            return false;
        }
        return true;
    }

    static Core* Acquire() {
        static Core core;
        static bool tried = false;
        if (!tried) {
            tried = true;
            core.ok = core.CreateDevice();
        }
        return core.ok ? &core : nullptr;
    }
};

Renderer::~Renderer() {
    root_.Reset();
    target_.Reset();
    dc_.Reset();
    core_ = nullptr;
}

ID2D1Factory1* Renderer::d2dFactory() const noexcept {
    return core_ ? core_->d2dFactory.Get() : nullptr;
}

bool Renderer::Init(HWND hwnd) {
    core_ = Core::Acquire();
    if (!core_) return false;

    HRESULT hr = core_->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateDeviceContext failed (0x%08X)", hr);
        return false;
    }
    hr = core_->dcomp->CreateTargetForHwnd(hwnd, TRUE, target_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateTargetForHwnd failed (0x%08X)", hr);
        return false;
    }
    hr = core_->dcomp->CreateVisual(root_.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateVisual failed (0x%08X)", hr);
        return false;
    }
    hr = target_->SetRoot(root_.Get());
    if (FAILED(hr)) {
        log::Line(L"Renderer: SetRoot failed (0x%08X)", hr);
        return false;
    }
    // 立即提交根视觉：面板这类在首次绘制前就显示的窗口必须先让视觉树生效。
    return SUCCEEDED(core_->dcomp->Commit());
}

bool Renderer::CreateSurface(UINT width, UINT height, ComPtr<IDXGISwapChain1>& outSwap,
                             ComPtr<IDCompositionVisual>& outVisual) {
    if (!core_ || !root_) return false;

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

    HRESULT hr = core_->factory->CreateSwapChainForComposition(core_->d3d.Get(), &desc, nullptr, outSwap.Put());
    if (FAILED(hr)) {
        log::Line(L"Renderer: CreateSwapChainForComposition(%ux%u) failed (0x%08X)", width, height, hr);
        return false;
    }

    hr = core_->dcomp->CreateVisual(outVisual.Put());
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
    if (!dc_ || !swap) return false;
    ComPtr<IDXGISurface> surface;
    HRESULT hr = swap->GetBuffer(0, IID_PPV_ARGS(surface.Put()));
    if (FAILED(hr)) return false;
    const D2D1_BITMAP_PROPERTIES1 props = TargetBitmapProps();
    hr = dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, outBitmap.Put());
    return SUCCEEDED(hr);
}

bool Renderer::Commit() {
    if (!core_) return false;
    return SUCCEEDED(core_->dcomp->Commit());
}

}  // namespace xs
