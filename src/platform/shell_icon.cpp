#include "platform/shell_icon.h"

#include <objbase.h>
#include <shobjidl_core.h>

#include <cstdlib>

#include "core/com_ptr.h"
#include "platform/log.h"

namespace xs {

bool ExtractShellIcon(const std::wstring& parsingName, int sizePx, IconPixels& out) {
    out.Clear();
    if (parsingName.empty() || sizePx <= 0) return false;

    ComPtr<IShellItem> item;
    HRESULT hr = SHCreateItemFromParsingName(parsingName.c_str(), nullptr, IID_PPV_ARGS(item.Put()));
    if (FAILED(hr)) {
        log::Line(L"Icon: SHCreateItemFromParsingName('%ls') failed (0x%08X)", parsingName.c_str(), hr);
        return false;
    }

    ComPtr<IShellItemImageFactory> factory;
    hr = item.Get()->QueryInterface(IID_PPV_ARGS(factory.Put()));
    if (FAILED(hr)) {
        log::Line(L"Icon: QI IShellItemImageFactory failed (0x%08X)", hr);
        return false;
    }

    HBITMAP hbmp = nullptr;
    SIZE want{sizePx, sizePx};
    hr = factory->GetImage(want, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbmp);
    if (FAILED(hr) || !hbmp) {
        log::Line(L"Icon: GetImage('%ls') failed (0x%08X)", parsingName.c_str(), hr);
        return false;
    }

    BITMAP bm{};
    const bool okBm = GetObjectW(hbmp, sizeof(bm), &bm) != 0;
    if (!okBm || bm.bmWidth <= 0 || bm.bmHeight <= 0 || bm.bmBitsPixel != 32) {
        log::Line(L"Icon: unexpected bitmap format (%dx%d, %ubpp)", bm.bmWidth, bm.bmHeight,
                  static_cast<unsigned>(bm.bmBitsPixel));
        DeleteObject(hbmp);
        return false;
    }

    const int w = bm.bmWidth;
    const int h = std::abs(bm.bmHeight);
    out.width = w;
    out.height = h;
    out.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // 负高度 = top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    HDC screenDc = GetDC(nullptr);
    const int got = GetDIBits(screenDc, hbmp, 0, static_cast<UINT>(h), out.bgra.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screenDc);
    DeleteObject(hbmp);

    if (got != h) {
        out.Clear();
        return false;
    }

    // 某些图标资源没有 alpha 通道，GetDIBits 拿到的 alpha 全为 0；按不透明处理。
    bool hasAlpha = false;
    for (size_t i = 3; i < out.bgra.size(); i += 4) {
        if (out.bgra[i] != 0) {
            hasAlpha = true;
            break;
        }
    }
    if (!hasAlpha) {
        for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 0xFF;
        return true;
    }
    // IShellItemImageFactory 返回的是直通 alpha（RGB 为原色、alpha 单独渐变），
    // 而图集纹理与 D2D 绘制都按预乘 alpha 处理：这里统一预乘，否则半透明边缘会发亮/镶彩边。
    for (size_t i = 0; i < out.bgra.size(); i += 4) {
        const unsigned a = out.bgra[i + 3];
        if (a == 0xFF) continue;
        out.bgra[i] = static_cast<uint8_t>((out.bgra[i] * a + 127u) / 255u);
        out.bgra[i + 1] = static_cast<uint8_t>((out.bgra[i + 1] * a + 127u) / 255u);
        out.bgra[i + 2] = static_cast<uint8_t>((out.bgra[i + 2] * a + 127u) / 255u);
    }
    return true;
}

}  // namespace xs
