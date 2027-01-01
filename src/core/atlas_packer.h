#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xs {

// 图集里一张图的槽位：所在页 + 页面内的像素矩形（不含 padding 边框）+ 页面代次 + 条目 id。
// 页面被回收重用（代次变化）或条目被移除/驱逐后，旧槽位自动失效（EntryAlive 返回 false）。
struct AtlasSlot {
    int page = -1;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    uint32_t epoch = 0;
    uint64_t id = 0;

    bool valid() const noexcept { return page >= 0 && w > 0 && h > 0; }
};

// 通用纹理图集打包器（纯逻辑，不依赖 D2D/GPU，可直接单元测试）。
// - 每页 pageSize×pageSize，货架式（shelf）打包，条目四周留 padding 像素透明边框避免采样串色
// - 每个条目按 key 去重；同 key 同尺寸重复 Acquire 返回原槽位并刷新 LRU 时间戳
// - 已有页都放不下且页数到 maxPages 时，按整页 LRU 回收最久未用的一页
//   （该页上的所有 key 收进 evicted，代次 epoch 递增），再在新回收的页上分配
// - 移除条目不会立即回收其面积（货架布局不压缩），整页被回收/清空时面积一并归还
class AtlasPacker {
public:
    AtlasPacker(int pageSize, size_t maxPages, int padding = 1);

    int pageSize() const noexcept { return pageSize_; }
    size_t maxPages() const noexcept { return maxPages_; }
    int padding() const noexcept { return padding_; }

    // 含两侧 padding 后能否放进一页（否则永远插不进去）。
    bool Fits(int w, int h) const noexcept;

    // 分配（或复用）槽位；失败返回 !valid()。evicted 可空。
    AtlasSlot Acquire(const std::wstring& key, int w, int h, std::vector<std::wstring>* evicted = nullptr);
    bool Contains(const std::wstring& key) const;
    bool Find(const std::wstring& key, AtlasSlot* out = nullptr) const;
    bool Touch(const std::wstring& key);
    bool Remove(const std::wstring& key);
    // 槽位对应的条目是否仍然存在（未被移除/驱逐，页面未被清空）。
    bool EntryAlive(const AtlasSlot& slot) const;
    // 清空所有条目并归还全部页面（代次递增，旧槽位全部失效）。
    void Clear();

    size_t entryCount() const noexcept { return entries_.size(); }
    size_t pageCount() const noexcept;
    size_t usedPixels(int page) const noexcept;  // 该页已占面积（含 padding）
    size_t pagePixels() const noexcept { return static_cast<size_t>(pageSize_) * static_cast<size_t>(pageSize_); }

private:
    struct Entry {
        std::wstring key;
        int w = 0;
        int h = 0;
        AtlasSlot slot;
        uint64_t lastUse = 0;
    };

    struct PageState {
        bool used = false;
        uint32_t epoch = 0;
        int cursorX = 0;  // 当前货架行已用宽度（含 padding）
        int shelfY = 0;   // 当前货架行顶边
        int shelfH = 0;   // 当前货架行高度（含 padding）
        uint64_t lastUse = 0;
        size_t usedArea = 0;
        std::vector<std::wstring> keys;
    };

    // 在指定页上按货架规则放置 w×h（含 padding），成功时更新页游标并给出内框左上角。
    bool PlaceOn(PageState& page, int w, int h, int* outX, int* outY) const;
    AtlasSlot Commit(size_t pageIndex, const std::wstring& key, int w, int h, int x, int y);
    void ResetPage(PageState& page, bool bumpEpoch);

    int pageSize_ = 0;
    size_t maxPages_ = 0;
    int padding_ = 0;
    uint64_t clock_ = 0;
    uint64_t nextId_ = 0;
    std::vector<PageState> pages_;
    std::unordered_map<std::wstring, Entry> entries_;
    std::unordered_set<uint64_t> liveIds_;
};

}  // namespace xs
