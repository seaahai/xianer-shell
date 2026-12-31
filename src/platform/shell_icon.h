#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace xs {

// 一张 32bpp 图标位图：预乘 alpha、top-down、像素顺序 BGRA。
struct IconPixels {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra;

    bool empty() const noexcept { return width <= 0 || height <= 0 || bgra.empty(); }
    void Clear() {
        width = 0;
        height = 0;
        bgra.clear();
    }
};

// 用 IShellItemImageFactory 提取图标（支持 exe / dll / lnk / shell: 等解析名）。
// 线程要求：调用线程需先 CoInitializeEx；本函数有跨进程调用开销，请放在工作线程。
bool ExtractShellIcon(const std::wstring& parsingName, int sizePx, IconPixels& out);

}  // namespace xs
