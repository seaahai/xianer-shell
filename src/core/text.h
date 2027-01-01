#pragma once

#include <d2d1_1.h>
#include <dwrite.h>

#include <string>
#include <vector>

#include "core/com_ptr.h"

namespace xs {

// DirectWrite 文本工具：按 (字号, 字重, 对齐, 换行) 缓存文本格式，避免每次绘制重建。
// 约定：只在 UI 线程使用；字号与矩形都是逻辑像素（DIP，96 DPI）。
class TextRenderer {
public:
    bool Init();

    // 返回缓存的格式；weight 取 DWRITE_FONT_WEIGHT_*。单行格式带省略号截断。
    // family 为空时用界面默认字体（微软雅黑 UI / Segoe UI）；给定时用该字体族（如符号字体）。
    IDWriteTextFormat* Format(float size, int weight, DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                              bool wrap = false, const wchar_t* family = nullptr);

    // 系统里是否装有该字体族（用于挑选 Segoe Fluent Icons / Segoe MDL2 Assets）。
    bool HasFamily(const wchar_t* family);

    void Draw(ID2D1DeviceContext* dc, const std::wstring& text, const D2D1_RECT_F& rect, IDWriteTextFormat* format,
              const D2D1_COLOR_F& color);

private:
    struct Entry {
        float size = 0.0f;
        int weight = 0;
        int align = 0;
        bool wrap = false;
        std::wstring family;
        ComPtr<IDWriteTextFormat> format;
    };

    ComPtr<IDWriteFactory> factory_;
    std::vector<Entry> formats_;
};

}  // namespace xs
