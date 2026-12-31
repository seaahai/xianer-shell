#include "platform/image_decode.h"

#include <wincodec.h>

#include <objbase.h>

#include <cstring>

namespace xs {

bool DecodeImageToBgra(const void* data, size_t size, DecodedImage& out) {
    out = DecodedImage{};
    if (!data || size == 0 || size > 0xFFFFFFFFull) return false;

    HGLOBAL mem = GlobalAlloc(GHND, size);
    if (!mem) return false;
    void* locked = GlobalLock(mem);
    if (!locked) {
        GlobalFree(mem);
        return false;
    }
    std::memcpy(locked, data, size);
    GlobalUnlock(mem);

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &stream)) || !stream) {
        GlobalFree(mem);
        return false;
    }

    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    bool ok = false;
    do {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&factory))) ||
            !factory) {
            break;
        }
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
            !decoder) {
            break;
        }
        if (FAILED(decoder->GetFrame(0, &frame)) || !frame) break;
        if (FAILED(factory->CreateFormatConverter(&converter)) || !converter) break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom))) {
            break;
        }
        UINT w = 0;
        UINT h = 0;
        if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) break;
        if (static_cast<uint64_t>(w) * static_cast<uint64_t>(h) > 64ull * 1024ull * 1024ull) break;

        out.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        if (FAILED(converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
            out.bgra.clear();
            break;
        }
        out.width = w;
        out.height = h;
        ok = true;
    } while (false);

    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    stream->Release();
    return ok;
}

}  // namespace xs
