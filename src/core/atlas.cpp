#include "core/atlas.h"

#include <d2d1_1helper.h>

#include <algorithm>
#include <cstring>

#include "core/renderer.h"

namespace xs {

BitmapAtlas::BitmapAtlas(int pageSize, size_t maxPages, int padding)
    : packer_(pageSize, maxPages, padding) {}

BitmapAtlas::~BitmapAtlas() { Release(); }

bool BitmapAtlas::EnsurePage(Renderer& renderer, int pageIndex, uint32_t epoch) {
    if (pageIndex < 0) return false;
    if (static_cast<size_t>(pageIndex) >= pages_.size()) pages_.resize(static_cast<size_t>(pageIndex) + 1);
    Page& page = pages_[static_cast<size_t>(pageIndex)];
    if (page.bitmap && page.epoch == epoch) return true;

    ID2D1DeviceContext* dc = renderer.dc();
    if (!dc) return false;
    const UINT dim = static_cast<UINT>(packer_.pageSize());
    const D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);

    ComPtr<ID2D1Bitmap> bmp;
    // 先按未初始化纹理创建（不需要先清零整页）；个别驱动/运行库不接受空 srcData 时退回零填充缓冲
    HRESULT hr = dc->CreateBitmap(D2D1::SizeU(dim, dim), nullptr, 0, &props, bmp.Put());
    if (FAILED(hr) || !bmp) {
        std::vector<uint8_t> zeros(static_cast<size_t>(dim) * dim * 4u, 0);
        hr = dc->CreateBitmap(D2D1::SizeU(dim, dim), zeros.data(), dim * 4u, &props, bmp.Put());
    }
    if (FAILED(hr) || !bmp) return false;
    page.bitmap = std::move(bmp);
    page.epoch = epoch;
    return true;
}

bool BitmapAtlas::Upload(Renderer& renderer, const AtlasSlot& slot, const IconPixels& px) {
    if (!EnsurePage(renderer, slot.page, slot.epoch)) return false;
    const int pad = packer_.padding();
    const int bw = px.width + pad * 2;
    const int bh = px.height + pad * 2;
    // 含透明边框的临时缓冲：既避免采样串色，也把复用槽位的旧边框像素清成透明
    std::vector<uint8_t> buf(static_cast<size_t>(bw) * static_cast<size_t>(bh) * 4u, 0);
    const size_t rowBytes = static_cast<size_t>(px.width) * 4u;
    for (int y = 0; y < px.height; ++y) {
        std::memcpy(buf.data() + (static_cast<size_t>(y + pad) * static_cast<size_t>(bw) + static_cast<size_t>(pad)) * 4u,
                    px.bgra.data() + static_cast<size_t>(y) * rowBytes, rowBytes);
    }
    const D2D1_RECT_U dst = D2D1::RectU(static_cast<UINT32>(slot.x - pad), static_cast<UINT32>(slot.y - pad),
                                        static_cast<UINT32>(slot.x + px.width + pad),
                                        static_cast<UINT32>(slot.y + px.height + pad));
    const HRESULT hr = pages_[static_cast<size_t>(slot.page)].bitmap->CopyFromMemory(&dst, buf.data(),
                                                                                     static_cast<UINT32>(bw * 4));
    if (FAILED(hr)) return false;
    return true;
}

bool BitmapAtlas::Insert(Renderer& renderer, const std::wstring& key, const IconPixels& px, AtlasSprite* out,
                         std::vector<std::wstring>* evicted) {
    if (px.empty() || key.empty()) return false;
    if (!packer_.Fits(px.width, px.height)) return false;

    AtlasSlot before;
    const bool hadSame = packer_.Find(key, &before);
    const AtlasSlot slot = packer_.Acquire(key, px.width, px.height, evicted);
    if (!slot.valid()) return false;

    // 同一 key 同尺寸且仍在同一槽位：像素已在纹理里，无需重新上传
    const bool alreadyUploaded = hadSame && before.id == slot.id;
    if (!alreadyUploaded) {
        if (!Upload(renderer, slot, px)) {
            packer_.Remove(key);
            return false;
        }
    }
    if (out) *out = slot;
    return true;
}

bool BitmapAtlas::Alive(const AtlasSprite& sprite) const {
    if (!sprite.valid() || sprite.page < 0 || static_cast<size_t>(sprite.page) >= pages_.size()) return false;
    const Page& page = pages_[static_cast<size_t>(sprite.page)];
    if (!page.bitmap || page.epoch != sprite.epoch) return false;
    return packer_.EntryAlive(sprite);
}

bool BitmapAtlas::Draw(ID2D1DeviceContext* dc, const AtlasSprite& sprite, const D2D1_RECT_F& dest, float opacity,
                       const D2D1_RECT_F* subRectPx) const {
    if (!dc || !Alive(sprite)) return false;
    D2D1_RECT_F src = D2D1::RectF(static_cast<float>(sprite.x), static_cast<float>(sprite.y),
                                  static_cast<float>(sprite.x + sprite.w), static_cast<float>(sprite.y + sprite.h));
    if (subRectPx) {
        const float l = std::clamp(subRectPx->left, 0.0f, static_cast<float>(sprite.w));
        const float t = std::clamp(subRectPx->top, 0.0f, static_cast<float>(sprite.h));
        const float r = std::clamp(subRectPx->right, 0.0f, static_cast<float>(sprite.w));
        const float b = std::clamp(subRectPx->bottom, 0.0f, static_cast<float>(sprite.h));
        if (r - l <= 0.0f || b - t <= 0.0f) return false;
        src = D2D1::RectF(static_cast<float>(sprite.x) + l, static_cast<float>(sprite.y) + t,
                          static_cast<float>(sprite.x) + r, static_cast<float>(sprite.y) + b);
    }
    dc->DrawBitmap(pages_[static_cast<size_t>(sprite.page)].bitmap.Get(), dest, opacity,
                   D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, &src);
    return true;
}

void BitmapAtlas::Release() {
    pages_.clear();
    packer_.Clear();
}

size_t BitmapAtlas::textureBytes() const noexcept {
    const size_t perPage = static_cast<size_t>(packer_.pageSize()) * static_cast<size_t>(packer_.pageSize()) * 4u;
    size_t bytes = 0;
    for (const Page& page : pages_) {
        if (page.bitmap) bytes += perPage;
    }
    return bytes;
}

}  // namespace xs
