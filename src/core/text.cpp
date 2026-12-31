#include "core/text.h"

namespace xs {

bool TextRenderer::Init() {
    if (factory_) return true;
    const HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                           reinterpret_cast<IUnknown**>(factory_.Put()));
    return SUCCEEDED(hr);
}

IDWriteTextFormat* TextRenderer::Format(float size, int weight, DWRITE_TEXT_ALIGNMENT align, bool wrap) {
    const int alignValue = static_cast<int>(align);
    for (auto& entry : formats_) {
        if (entry.size == size && entry.weight == weight && entry.align == alignValue && entry.wrap == wrap) {
            return entry.format.Get();
        }
    }
    if (!factory_) return nullptr;

    ComPtr<IDWriteTextFormat> fmt;
    // 中文界面优先微软雅黑 UI；系统没有该字体时退回 Segoe UI
    HRESULT hr = factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
                                            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN",
                                            fmt.Put());
    if (FAILED(hr)) {
        hr = factory_->CreateTextFormat(L"Segoe UI", nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN",
                                        fmt.Put());
        if (FAILED(hr)) return nullptr;
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!wrap) {
        DWRITE_TRIMMING trimming{};
        trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        fmt->SetTrimming(&trimming, nullptr);
    }

    formats_.push_back(Entry{size, weight, alignValue, wrap, std::move(fmt)});
    return formats_.back().format.Get();
}

void TextRenderer::Draw(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect,
                        IDWriteTextFormat* format, const D2D1_COLOR_F& color) {
    if (!dc || !format || text.empty()) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (FAILED(dc->CreateSolidColorBrush(color, brush.Put()))) return;
    dc->DrawText(text.c_str(), static_cast<UINT32>(text.size()), format, rect, brush.Get(),
                 D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

}  // namespace xs
