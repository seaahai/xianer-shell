#pragma once

#include <windows.h>

#include <d2d1_1.h>

#include <string>
#include <vector>

#include "core/atlas_packer.h"
#include "core/com_ptr.h"
#include "platform/shell_icon.h"

namespace xs {

class Renderer;

// 图集里的一个精灵：与打包器的槽位同构（页号、像素矩形、页面代次、条目 id）。
using AtlasSprite = AtlasSlot;

// 通用位图图集（GPU 侧）：在 process-wide 共享的 D2D 设备上分配若干 pageSize×pageSize 的
// 纹理页，把许多小图标/缩略图打包进同一张纹理；打包与 LRU 整页驱逐由 AtlasPacker 完成。
// - 每张图写入时四周留 1px 透明边框（padding），线性采样不会串到邻居像素
// - Insert 时若目标页尚未创建（或代次变化）才新建纹理页，之后用 CopyFromMemory 只更新槽位小矩形
// - 调用方通过 AtlasSprite 绘制（Draw），精灵失效（被驱逐/窗口释放）时 Draw 返回 false
// - 所有方法都在 UI 线程调用；Release 释放全部纹理页（隐藏/关闭窗口时归还显存）
class BitmapAtlas {
public:
    explicit BitmapAtlas(int pageSize = 1024, size_t maxPages = 2, int padding = 1);
    ~BitmapAtlas();

    BitmapAtlas(const BitmapAtlas&) = delete;
    BitmapAtlas& operator=(const BitmapAtlas&) = delete;

    // 插入（或复用）key 对应的像素。已存在且尺寸相同只刷新 LRU、不重复上传。
    // 放不下（尺寸超过一页）、创建纹理或上传失败返回 false；被整页驱逐的 key 通过 evicted 返回。
    bool Insert(Renderer& renderer, const std::wstring& key, const IconPixels& px, AtlasSprite* out = nullptr,
                std::vector<std::wstring>* evicted = nullptr);

    bool Contains(const std::wstring& key) const { return packer_.Contains(key); }
    bool Find(const std::wstring& key, AtlasSprite* out = nullptr) const { return packer_.Find(key, out); }
    bool Touch(const std::wstring& key) { return packer_.Touch(key); }
    void Remove(const std::wstring& key) { packer_.Remove(key); }

    // 精灵是否仍可绘制：所在页纹理存在且代次一致，条目仍存在。
    bool Alive(const AtlasSprite& sprite) const;
    // 把精灵（或它在精灵内的像素子矩形 subRectPx）画到 dest；失败返回 false。
    bool Draw(ID2D1DeviceContext* dc, const AtlasSprite& sprite, const D2D1_RECT_F& dest, float opacity = 1.0f,
              const D2D1_RECT_F* subRectPx = nullptr) const;

    // 释放全部纹理页与条目（对象仍可复用，下次 Insert 重新建页）。
    void Release();

    size_t entryCount() const noexcept { return packer_.entryCount(); }
    size_t pageCount() const noexcept { return packer_.pageCount(); }
    size_t textureBytes() const noexcept;
    int pageSize() const noexcept { return packer_.pageSize(); }

private:
    struct Page {
        ComPtr<ID2D1Bitmap> bitmap;
        uint32_t epoch = 0;
    };

    bool EnsurePage(Renderer& renderer, int pageIndex, uint32_t epoch);
    bool Upload(Renderer& renderer, const AtlasSlot& slot, const IconPixels& px);

    AtlasPacker packer_;
    std::vector<Page> pages_;
};

}  // namespace xs
