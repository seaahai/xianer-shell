#include "core/text.h"

#include <cwchar>

namespace xs {

bool TextRenderer::Init() {
    if (factory_) return true;
    const HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                           reinterpret_cast<IUnknown**>(factory_.Put()));
    return SUCCEEDED(hr);
}

bool TextRenderer::HasFamily(const wchar_t* family) {
    if (!family || !family[0] || !Init()) return false;
    ComPtr<IDWriteFontCollection> collection;
    if (FAILED(factory_->GetSystemFontCollection(collection.Put(), FALSE)) || !collection) return false;
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (FAILED(collection->FindFamilyName(family, &index, &exists))) return false;
    return exists != FALSE;
}

IDWriteTextFormat* TextRenderer::Format(float size, int weight, DWRITE_TEXT_ALIGNMENT align, bool wrap,
                                        const wchar_t* family) {
    const std::wstring familyName = family ? family : L"";
    const int alignValue = static_cast<int>(align);
    for (auto& entry : formats_) {
        if (entry.size == size && entry.weight == weight && entry.align == alignValue && entry.wrap == wrap &&
            entry.family == familyName) {
            return entry.format.Get();
        }
    }
    if (!factory_) return nullptr;

    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = E_FAIL;
    if (!familyName.empty()) {
        hr = factory_->CreateTextFormat(familyName.c_str(), nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN",
                                        fmt.Put());
        if (FAILED(hr) || !fmt) fmt.Reset();
    }
    if (!fmt) {
        // 中文界面优先微软雅黑 UI；系统没有该字体时退回 Segoe UI
        hr = factory_->CreateTextFormat(L"Microsoft YaHei UI", nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN",
                                        fmt.Put());
        if (FAILED(hr) || !fmt) {
            fmt.Reset();
            hr = factory_->CreateTextFormat(L"Segoe UI", nullptr, static_cast<DWRITE_FONT_WEIGHT>(weight),
                                            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN",
                                            fmt.Put());
            if (FAILED(hr) || !fmt) return nullptr;
        }
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!wrap) {
        DWRITE_TRIMMING trimming{};
        trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        fmt->SetTrimming(&trimming, nullptr);
    }

    formats_.push_back(Entry{size, weight, alignValue, wrap, familyName, std::move(fmt)});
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
