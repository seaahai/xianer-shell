#include "core/atlas_packer.h"

#include <algorithm>
#include <limits>

namespace xs {

AtlasPacker::AtlasPacker(int pageSize, size_t maxPages, int padding) {
    if (padding < 0) padding = 0;
    padding_ = padding;
    // 至少能放下一张 1×1（含两侧 padding）的图
    const int minimum = padding_ * 2 + 1;
    pageSize_ = pageSize < minimum ? minimum : pageSize;
    maxPages_ = maxPages == 0 ? 1 : maxPages;
    pages_.resize(maxPages_);
}

bool AtlasPacker::Fits(int w, int h) const noexcept {
    if (w <= 0 || h <= 0) return false;
    const int needW = w + padding_ * 2;
    const int needH = h + padding_ * 2;
    return needW <= pageSize_ && needH <= pageSize_;
}

bool AtlasPacker::PlaceOn(PageState& page, int w, int h, int* outX, int* outY) const {
    if (!Fits(w, h)) return false;
    const int needW = w + padding_ * 2;
    const int needH = h + padding_ * 2;
    int cx = page.used ? page.cursorX : 0;
    int sy = page.used ? page.shelfY : 0;
    int sh = page.used ? page.shelfH : 0;

    auto fitsHere = [&](int x, int y, int shelfH) {
        return x + needW <= pageSize_ && y + std::max(shelfH, needH) <= pageSize_;
    };
    if (!fitsHere(cx, sy, sh)) {
        if (cx == 0) return false;  // 空行都放不下（高度不够）
        sy += sh;                   // 换到下一行
        cx = 0;
        sh = 0;
        if (!fitsHere(cx, sy, sh)) return false;
    }
    *outX = cx + padding_;
    *outY = sy + padding_;
    page.cursorX = cx + needW;
    page.shelfY = sy;
    page.shelfH = std::max(sh, needH);
    return true;
}

AtlasSlot AtlasPacker::Commit(size_t pageIndex, const std::wstring& key, int w, int h, int x, int y) {
    const uint64_t now = ++clock_;
    PageState& page = pages_[pageIndex];
    AtlasSlot slot;
    slot.page = static_cast<int>(pageIndex);
    slot.x = x;
    slot.y = y;
    slot.w = w;
    slot.h = h;
    slot.epoch = page.epoch;
    slot.id = ++nextId_;

    Entry entry;
    entry.key = key;
    entry.w = w;
    entry.h = h;
    entry.slot = slot;
    entry.lastUse = now;
    entries_[key] = entry;
    liveIds_.insert(slot.id);
    page.keys.push_back(key);
    page.usedArea += static_cast<size_t>(w + padding_ * 2) * static_cast<size_t>(h + padding_ * 2);
    page.lastUse = now;
    return slot;
}

void AtlasPacker::ResetPage(PageState& page, bool bumpEpoch) {
    if (bumpEpoch) page.epoch += 1;
    page.used = false;
    page.cursorX = 0;
    page.shelfY = 0;
    page.shelfH = 0;
    page.lastUse = 0;
    page.usedArea = 0;
    page.keys.clear();
}

AtlasSlot AtlasPacker::Acquire(const std::wstring& key, int w, int h, std::vector<std::wstring>* evicted) {
    AtlasSlot bad;
    if (key.empty() || !Fits(w, h)) return bad;

    auto existing = entries_.find(key);
    if (existing != entries_.end()) {
        if (existing->second.w == w && existing->second.h == h) {
            const uint64_t now = ++clock_;
            existing->second.lastUse = now;
            pages_[static_cast<size_t>(existing->second.slot.page)].lastUse = now;
            return existing->second.slot;
        }
        Remove(key);  // 尺寸变了：放掉旧条目，重新分配
    }

    // 1) 已有页里找空位（按下标顺序，优先填满较早的页）
    for (size_t pi = 0; pi < pages_.size(); ++pi) {
        if (!pages_[pi].used) continue;
        int x = 0;
        int y = 0;
        if (PlaceOn(pages_[pi], w, h, &x, &y)) return Commit(pi, key, w, h, x, y);
    }

    // 2) 还没用过的页
    for (size_t pi = 0; pi < pages_.size(); ++pi) {
        if (pages_[pi].used) continue;
        PageState& page = pages_[pi];
        ResetPage(page, true);
        page.used = true;
        int x = 0;
        int y = 0;
        if (PlaceOn(page, w, h, &x, &y)) return Commit(pi, key, w, h, x, y);
        ResetPage(page, false);
    }

    // 3) 所有页都满了：整页回收最久未用的那一页
    size_t victim = pages_.size();
    uint64_t oldest = std::numeric_limits<uint64_t>::max();
    for (size_t pi = 0; pi < pages_.size(); ++pi) {
        if (pages_[pi].used && pages_[pi].lastUse < oldest) {
            oldest = pages_[pi].lastUse;
            victim = pi;
        }
    }
    if (victim == pages_.size()) return bad;

    PageState& page = pages_[victim];
    for (const std::wstring& k : page.keys) {
        if (evicted) evicted->push_back(k);
        auto it = entries_.find(k);
        if (it != entries_.end()) {
            liveIds_.erase(it->second.slot.id);
            entries_.erase(it);
        }
    }
    // 保留代次递增：旧精灵在页回收后立即失效
    const uint32_t nextEpoch = page.epoch + 1;
    ResetPage(page, false);
    page.epoch = nextEpoch;
    page.used = true;
    int x = 0;
    int y = 0;
    if (!PlaceOn(page, w, h, &x, &y)) {
        ResetPage(page, false);
        return bad;
    }
    return Commit(victim, key, w, h, x, y);
}

bool AtlasPacker::Contains(const std::wstring& key) const {
    return entries_.find(key) != entries_.end();
}

bool AtlasPacker::Find(const std::wstring& key, AtlasSlot* out) const {
    auto it = entries_.find(key);
    if (it == entries_.end()) return false;
    if (out) *out = it->second.slot;
    return true;
}

bool AtlasPacker::Touch(const std::wstring& key) {
    auto it = entries_.find(key);
    if (it == entries_.end()) return false;
    const uint64_t now = ++clock_;
    it->second.lastUse = now;
    pages_[static_cast<size_t>(it->second.slot.page)].lastUse = now;
    return true;
}

bool AtlasPacker::Remove(const std::wstring& key) {
    auto it = entries_.find(key);
    if (it == entries_.end()) return false;
    PageState& page = pages_[static_cast<size_t>(it->second.slot.page)];
    const size_t area = static_cast<size_t>(it->second.w + padding_ * 2) *
                        static_cast<size_t>(it->second.h + padding_ * 2);
    page.usedArea = page.usedArea > area ? page.usedArea - area : 0;
    page.keys.erase(std::remove(page.keys.begin(), page.keys.end(), key), page.keys.end());
    liveIds_.erase(it->second.slot.id);
    entries_.erase(it);
    if (page.keys.empty()) ResetPage(page, true);  // 页空了：归还给下次分配，旧槽位失效
    return true;
}

bool AtlasPacker::EntryAlive(const AtlasSlot& slot) const {
    if (!slot.valid() || slot.id == 0) return false;
    return liveIds_.find(slot.id) != liveIds_.end();
}

void AtlasPacker::Clear() {
    entries_.clear();
    liveIds_.clear();
    for (PageState& page : pages_) {
        const bool wasUsed = page.used;
        ResetPage(page, wasUsed);  // 用过的页递增代次，旧精灵失效
    }
}

size_t AtlasPacker::pageCount() const noexcept {
    size_t n = 0;
    for (const PageState& page : pages_) {
        if (page.used) ++n;
    }
    return n;
}

size_t AtlasPacker::usedPixels(int page) const noexcept {
    if (page < 0 || static_cast<size_t>(page) >= pages_.size()) return 0;
    return pages_[static_cast<size_t>(page)].usedArea;
}

}  // namespace xs
