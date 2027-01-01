#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/shell_icon.h"

namespace xs {

// 通用图标/缩略图缓存（内存 LRU + 磁盘），供 Dock、启动台（图标）和设置面板（在线壁纸缩略图）共用。
// - 磁盘：%LOCALAPPDATA%\XianerShell\cache\icons\<sizePx>\<key>.bin（图标按像素尺寸分目录，
//   这样启动台裁剪过期图标不会误删其它窗口/DPI 的缓存）
//            %LOCALAPPDATA%\XianerShell\cache\thumbs\<key>.thumb（缩略图）
//   每个文件头记录版本、类别、宽高、请求尺寸、源指纹（文件大小+修改时间 或 URL 哈希）与键；
//   源指纹变化或类别/键/尺寸不符时自动失效。
// - 内存：按字节数与条目数双向封顶的 LRU，键为（类别、键、尺寸），指纹不符也失效；
//   指纹为 0（如 shell:AppsFolder 这类没有磁盘文件的解析名）只进内存缓存，不落盘。
// - 线程约定：所有方法线程安全；Load/Store/Prune 的磁盘 I/O 不在 UI 线程调用。

enum class AssetKind : uint32_t { Icon = 1, Thumb = 2 };

// 资源加载结果来源：未命中 / 内存 LRU / 磁盘缓存。
enum class AssetHit { Miss = 0, Memory = 1, Disk = 2 };

constexpr uint32_t kAssetCacheVersion = 2;  // v2：图标改为预乘 alpha（v1 为直通 alpha，需作废）
constexpr int kAssetCacheMaxDim = 2048;
constexpr size_t kAssetCacheMaxPixelBytes = 16 * 1024 * 1024;
constexpr size_t kAssetCacheMaxKeyChars = 1024;
constexpr size_t kAssetMemoryDefaultBytes = 24 * 1024 * 1024;
constexpr size_t kAssetMemoryDefaultEntries = 512;

struct AssetDiskRecord {
    AssetKind kind = AssetKind::Icon;
    int width = 0;
    int height = 0;
    int sizePx = 0;
    uint64_t stamp = 0;
    std::wstring key;
    std::vector<uint8_t> bgra;
};

// 文件指纹：大小 + 最后写入时间 → FNV-1a 64；文件不存在/不可读返回 0。
uint64_t AssetFileStamp(const std::wstring& path);
// 文本指纹（如缩略图 URL）：FNV-1a 64；空串返回 0。
uint64_t AssetTextStamp(const std::wstring& text);
// 缓存文件键：键小写化、'/' 归一为 '\\'，与尺寸一起做 FNV-1a 64 → 16 位十六进制。
std::wstring AssetCacheKey(const std::wstring& key, int sizePx);

// 缓存目录：Icon → cache\icons\<sizePx>；Thumb → cache\thumbs。
std::wstring AssetCacheDir(AssetKind kind, int sizePx);

// 图集里的键：图标按「路径 + 像素尺寸」区分（不同 DPI 的位图尺寸不同）。
std::wstring AssetIconKey(const std::wstring& source, int sizePx);
// 网络缩略图的缓存键（按壁纸 id）。
std::wstring AssetThumbKey(long long id);

// 序列化 / 反序列化单条记录（纯内存操作，不碰文件系统）。
bool AssetCacheEncode(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, const IconPixels& px,
                      std::vector<uint8_t>& out);
bool AssetCacheDecode(const uint8_t* data, size_t size, AssetKind wantKind, AssetDiskRecord& out);

// 位图缩放：长边超过 maxEdge 时按面积平均（预乘 BGRA）缩到 maxEdge；否则原样拷贝。
IconPixels DownscalePixels(const IconPixels& src, int maxEdge);

class AssetDiskCache {
public:
    // dir 为空时用 AssetCacheDir(kind, sizePx)。
    explicit AssetDiskCache(AssetKind kind, int sizePx, std::wstring dir = {});

    AssetKind kind() const noexcept { return kind_; }
    int sizePx() const noexcept { return sizePx_; }
    const std::wstring& dir() const noexcept { return dir_; }
    std::wstring FileFor(const std::wstring& key) const;

    // 命中条件：文件可读、头部合法、类别/键/尺寸/指纹全部一致。
    bool Load(const std::wstring& key, uint64_t stamp, IconPixels& out) const;
    // 写入：先写同目录临时文件并 FlushFileBuffers，再原子替换目标文件；目录按需逐级创建。
    bool Store(const std::wstring& key, uint64_t stamp, const IconPixels& px) const;
    // 删除 keepKeys 之外的缓存文件（已卸载应用留下的）；返回删除数量。
    size_t Prune(const std::vector<std::wstring>& keepKeys) const;

private:
    AssetKind kind_ = AssetKind::Icon;
    int sizePx_ = 0;
    std::wstring dir_;
};

class AssetMemoryCache {
public:
    explicit AssetMemoryCache(size_t maxBytes = kAssetMemoryDefaultBytes,
                              size_t maxEntries = kAssetMemoryDefaultEntries);

    // 先查内存 LRU；未命中且提供 disk 且指纹非 0 时查磁盘，磁盘命中会回填内存。
    AssetHit Load(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, IconPixels& out,
                  const AssetDiskCache* disk = nullptr);
    // 写入内存；提供 disk 且指纹非 0 时同时落盘（写盘失败不影响内存缓存）。
    void Store(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, const IconPixels& px,
               const AssetDiskCache* disk = nullptr);

    // 只查内存 LRU（不碰磁盘、不改命中/未命中统计）；命中时刷新 LRU。UI 线程可用。
    bool Peek(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, IconPixels& out);

    void Clear();
    void SetLimits(size_t maxBytes, size_t maxEntries);
    size_t bytes() const;
    size_t entryCount() const;
    size_t memoryHits() const;
    size_t diskHits() const;
    size_t misses() const;

private:
    struct Key {
        AssetKind kind = AssetKind::Icon;
        std::wstring name;
        int sizePx = 0;
        bool operator==(const Key& other) const noexcept {
            return kind == other.kind && sizePx == other.sizePx && name == other.name;
        }
    };
    struct KeyHash {
        size_t operator()(const Key& k) const noexcept;
    };
    struct Entry {
        uint64_t stamp = 0;
        IconPixels px;
        uint64_t lastUse = 0;
    };
    void StoreLocked(const Key& k, uint64_t stamp, const IconPixels& px);
    void EvictLocked();

    mutable std::mutex mutex_;
    size_t maxBytes_ = kAssetMemoryDefaultBytes;
    size_t maxEntries_ = kAssetMemoryDefaultEntries;
    size_t bytes_ = 0;
    uint64_t clock_ = 0;
    size_t memoryHits_ = 0;
    size_t diskHits_ = 0;
    size_t misses_ = 0;
    std::unordered_map<Key, Entry, KeyHash> entries_;
};

// 进程共享的内存缓存（各窗口的后台工作线程共用，图标在 Dock 与启动台之间也能互相命中）。
AssetMemoryCache& SharedAssetCache();

}  // namespace xs
