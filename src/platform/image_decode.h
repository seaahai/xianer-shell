#pragma once

#include <windows.h>

#include <cstdint>
#include <vector>

namespace xs {

struct DecodedImage {
    UINT width = 0;
    UINT height = 0;
    std::vector<uint8_t> bgra;  // 预乘 alpha，行优先，stride = width * 4

    bool empty() const noexcept { return width == 0 || height == 0 || bgra.empty(); }
};

// 用 WIC 把内存中的图片解码为 32bpp 预乘 BGRA。工作线程调用（线程内需已初始化 COM）。
bool DecodeImageToBgra(const void* data, size_t size, DecodedImage& out);

}  // namespace xs
