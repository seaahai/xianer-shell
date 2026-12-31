#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "platform/shell_icon.h"

namespace xs {

// 启动台图标磁盘缓存：%LOCALAPPDATA%\XianerShell\cache\launchpad\icons\<key>.bin
// 每个图标一个文件，头部记录版本、宽高、源文件指纹（大小 + 修改时间混合的 stamp）与源路径，
// 后面紧跟 BGRA（预乘 alpha）像素。快捷方式或 exe 被替换后 stamp 变化，缓存自动失效重写。
// 线程约定：Load/Store/Prune 都是阻塞文件 I/O，只能在图标工作线程调用（或单元测试）。

constexpr uint32_t kIconCacheVersion = 1;
constexpr uint32_t kIconCacheMaxDim = 512;
constexpr size_t kIconCacheMaxPixelBytes = 512 * 1024;  // 单个图标像素上限（安全限制）
constexpr size_t kIconCacheMaxPathChars = 4096;

struct IconCacheRecord {
    int width = 0;
    int height = 0;
    uint64_t stamp = 0;
    std::wstring sourcePath;
    std::vector<uint8_t> bgra;
};

// 源文件指纹：文件大小 + 最后写入时间 → FNV-1a 64；文件不存在/不可读返回 0。
uint64_t IconCacheStamp(const std::wstring& sourcePath);

// 源路径 → 缓存文件名（小写化、'/' 归一为 '\\' 后 FNV-1a 64，16 位十六进制）。
std::wstring IconCacheKey(const std::wstring& sourcePath);

// 缓存目录（不含创建逻辑）。
std::wstring IconCacheDir();

// 序列化 / 反序列化单条图标记录（纯内存操作，不碰文件系统）。
bool IconCacheEncode(const std::wstring& sourcePath, uint64_t stamp, const IconPixels& px,
                     std::vector<uint8_t>& out);
bool IconCacheDecode(const uint8_t* data, size_t size, IconCacheRecord& out);

class IconDiskCache {
public:
    explicit IconDiskCache(std::wstring dir = {});

    const std::wstring& dir() const noexcept { return dir_; }
    std::wstring FileFor(const std::wstring& sourcePath) const;

    // 命中条件：文件可读、头部合法、源路径与 stamp 都与当前源文件一致。
    bool Load(const std::wstring& sourcePath, uint64_t stamp, IconPixels& out) const;
    // 写入：先写同目录临时文件并 FlushFileBuffers，再原子替换目标文件；目录按需逐级创建。
    bool Store(const std::wstring& sourcePath, uint64_t stamp, const IconPixels& px) const;
    // 删除 keepPaths 之外的 *.bin（已卸载应用留下的缓存）；返回删除数量。
    size_t Prune(const std::vector<std::wstring>& keepPaths) const;

private:
    std::wstring dir_;
};

}  // namespace xs
