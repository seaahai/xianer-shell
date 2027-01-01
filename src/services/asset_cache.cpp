#include "services/asset_cache.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "platform/paths.h"

namespace xs {
namespace {

constexpr char kMagic[4] = {'X', 'A', 'S', 'T'};
// magic(4) + version(4) + kind(4) + width(4) + height(4) + sizePx(4) + stamp(8) + keyChars(4)
constexpr size_t kHeaderFixed = 4 + 4 + 4 + 4 + 4 + 4 + 8 + 4;
constexpr size_t kPixelBytesField = 4;

void PutU32(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void PutU64(std::vector<uint8_t>& b, uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
}

uint32_t GetU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t GetU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (i * 8);
    return v;
}

std::wstring ToHex64(uint64_t v) {
    wchar_t buf[17]{};
    for (int i = 15; i >= 0; --i) {
        const int nibble = static_cast<int>(v & 0xF);
        buf[i] = static_cast<wchar_t>(nibble < 10 ? L'0' + nibble : L'A' + (nibble - 10));
        v >>= 4;
    }
    return std::wstring(buf, 16);
}

bool EnsureDirTree(const std::wstring& dir) {
    if (dir.empty()) return false;
    for (size_t pos = 0; pos <= dir.size(); ++pos) {
        if (pos == dir.size() || dir[pos] == L'\\') {
            // 跳过盘符（"C:"）本身与 UNC 前缀空段
            if (pos == 0 || (pos == 2 && dir[1] == L':')) continue;
            const std::wstring sub = dir.substr(0, pos);
            if (!CreateDirectoryW(sub.c_str(), nullptr)) {
                const DWORD err = GetLastError();
                if (err != ERROR_ALREADY_EXISTS) return false;
            }
        }
    }
    const DWORD attr = GetFileAttributesW(dir.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

const wchar_t* ExtensionFor(AssetKind kind) { return kind == AssetKind::Thumb ? L".thumb" : L".bin"; }

}  // namespace

uint64_t AssetFileStamp(const std::wstring& path) {
    if (path.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    const uint64_t size = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
    const uint64_t mtime =
        (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) | fad.ftLastWriteTime.dwLowDateTime;
    uint64_t h = 14695981039346656037ull;
    for (int i = 0; i < 8; ++i) {
        h ^= (size >> (i * 8)) & 0xFF;
        h *= 1099511628211ull;
    }
    for (int i = 0; i < 8; ++i) {
        h ^= (mtime >> (i * 8)) & 0xFF;
        h *= 1099511628211ull;
    }
    return h == 0 ? 1 : h;
}

uint64_t AssetTextStamp(const std::wstring& text) {
    if (text.empty()) return 0;
    uint64_t h = 14695981039346656037ull;
    for (wchar_t c : text) {
        h ^= static_cast<uint64_t>(static_cast<uint16_t>(c));
        h *= 1099511628211ull;
    }
    return h == 0 ? 1 : h;
}

std::wstring AssetCacheKey(const std::wstring& key, int sizePx) {
    uint64_t h = 14695981039346656037ull;
    auto mix = [&h](uint16_t u) {
        h ^= static_cast<uint64_t>(u);
        h *= 1099511628211ull;
    };
    for (wchar_t c : key) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (c == L'/') c = L'\\';
        mix(static_cast<uint16_t>(c));
    }
    mix(0x7C);  // '|'：把尺寸并入指纹，避免不同尺寸互相覆盖
    for (wchar_t c : std::to_wstring(sizePx)) mix(static_cast<uint16_t>(c));
    return ToHex64(h);
}

std::wstring AssetCacheDir(AssetKind kind, int sizePx) {
    const std::wstring app = paths::AppDataDir();
    if (app.empty()) return {};
    if (kind == AssetKind::Icon) {
        return app + L"\\cache\\icons\\" + std::to_wstring(sizePx < 0 ? 0 : sizePx);
    }
    return app + L"\\cache\\thumbs";
}

std::wstring AssetIconKey(const std::wstring& source, int sizePx) {
    return L"icon:" + source + L"|" + std::to_wstring(sizePx);
}

std::wstring AssetThumbKey(long long id) { return L"thumb:" + std::to_wstring(id); }

bool AssetCacheEncode(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, const IconPixels& px,
                      std::vector<uint8_t>& out) {
    out.clear();
    if (kind != AssetKind::Icon && kind != AssetKind::Thumb) return false;
    if (key.empty() || key.size() > kAssetCacheMaxKeyChars || stamp == 0 || sizePx < 0) return false;
    if (px.empty()) return false;
    if (px.width > kAssetCacheMaxDim || px.height > kAssetCacheMaxDim) return false;
    const size_t pixelBytes = static_cast<size_t>(px.width) * static_cast<size_t>(px.height) * 4u;
    if (px.bgra.size() != pixelBytes || pixelBytes > kAssetCacheMaxPixelBytes) return false;

    const size_t keyBytes = key.size() * sizeof(wchar_t);
    out.reserve(kHeaderFixed + keyBytes + kPixelBytesField + pixelBytes);
    out.insert(out.end(), kMagic, kMagic + 4);
    PutU32(out, kAssetCacheVersion);
    PutU32(out, static_cast<uint32_t>(kind));
    PutU32(out, static_cast<uint32_t>(px.width));
    PutU32(out, static_cast<uint32_t>(px.height));
    PutU32(out, static_cast<uint32_t>(sizePx));
    PutU64(out, stamp);
    PutU32(out, static_cast<uint32_t>(key.size()));
    const auto* raw = reinterpret_cast<const uint8_t*>(key.data());
    out.insert(out.end(), raw, raw + keyBytes);
    PutU32(out, static_cast<uint32_t>(pixelBytes));
    out.insert(out.end(), px.bgra.begin(), px.bgra.end());
    return true;
}

bool AssetCacheDecode(const uint8_t* data, size_t size, AssetKind wantKind, AssetDiskRecord& out) {
    out = AssetDiskRecord{};
    if (!data || size < kHeaderFixed + kPixelBytesField) return false;
    if (std::memcmp(data, kMagic, 4) != 0) return false;
    if (GetU32(data + 4) != kAssetCacheVersion) return false;
    if (GetU32(data + 8) != static_cast<uint32_t>(wantKind)) return false;
    const uint32_t w = GetU32(data + 12);
    const uint32_t h = GetU32(data + 16);
    const uint32_t sizePx = GetU32(data + 20);
    if (w == 0 || h == 0 || w > static_cast<uint32_t>(kAssetCacheMaxDim) ||
        h > static_cast<uint32_t>(kAssetCacheMaxDim)) {
        return false;
    }
    if (sizePx > 8192) return false;
    const uint64_t stamp = GetU64(data + 24);
    if (stamp == 0) return false;
    const uint32_t keyChars = GetU32(data + 32);
    if (keyChars == 0 || keyChars > kAssetCacheMaxKeyChars) return false;
    const size_t keyBytes = static_cast<size_t>(keyChars) * sizeof(wchar_t);
    const size_t afterKey = kHeaderFixed + keyBytes;
    if (size < afterKey + kPixelBytesField) return false;
    const uint32_t pixelBytes = GetU32(data + afterKey);
    const size_t expected = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    if (pixelBytes != expected || pixelBytes > kAssetCacheMaxPixelBytes) return false;
    if (size != afterKey + kPixelBytesField + pixelBytes) return false;

    out.kind = wantKind;
    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.sizePx = static_cast<int>(sizePx);
    out.stamp = stamp;
    out.key.assign(reinterpret_cast<const wchar_t*>(data + kHeaderFixed), keyChars);
    const uint8_t* pixels = data + afterKey + kPixelBytesField;
    out.bgra.assign(pixels, pixels + pixelBytes);
    return true;
}

IconPixels DownscalePixels(const IconPixels& src, int maxEdge) {
    IconPixels out;
    if (src.empty() || maxEdge <= 0 || src.bgra.size() != static_cast<size_t>(src.width) * src.height * 4u) return out;
    const int sw = src.width;
    const int sh = src.height;
    const int longest = sw > sh ? sw : sh;
    if (longest <= maxEdge) {
        out = src;
        return out;
    }
    const double scale = static_cast<double>(maxEdge) / static_cast<double>(longest);
    int dw = static_cast<int>(std::lround(sw * scale));
    int dh = static_cast<int>(std::lround(sh * scale));
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    out.width = dw;
    out.height = dh;
    out.bgra.assign(static_cast<size_t>(dw) * static_cast<size_t>(dh) * 4u, 0);

    const double xRatio = static_cast<double>(sw) / static_cast<double>(dw);
    const double yRatio = static_cast<double>(sh) / static_cast<double>(dh);
    for (int dy = 0; dy < dh; ++dy) {
        const double y0 = dy * yRatio;
        const double y1 = (dy + 1) * yRatio;
        int iy0 = static_cast<int>(std::floor(y0));
        int iy1 = static_cast<int>(std::ceil(y1)) - 1;
        if (iy0 < 0) iy0 = 0;
        if (iy1 > sh - 1) iy1 = sh - 1;
        for (int dx = 0; dx < dw; ++dx) {
            const double x0 = dx * xRatio;
            const double x1 = (dx + 1) * xRatio;
            int ix0 = static_cast<int>(std::floor(x0));
            int ix1 = static_cast<int>(std::ceil(x1)) - 1;
            if (ix0 < 0) ix0 = 0;
            if (ix1 > sw - 1) ix1 = sw - 1;
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            double wsum = 0.0;
            for (int sy = iy0; sy <= iy1; ++sy) {
                const double wy = std::min(y1, static_cast<double>(sy) + 1.0) - std::max(y0, static_cast<double>(sy));
                if (wy <= 0.0) continue;
                for (int sx = ix0; sx <= ix1; ++sx) {
                    const double wx =
                        std::min(x1, static_cast<double>(sx) + 1.0) - std::max(x0, static_cast<double>(sx));
                    if (wx <= 0.0) continue;
                    const double weight = wx * wy;
                    const uint8_t* p = src.bgra.data() + (static_cast<size_t>(sy) * static_cast<size_t>(sw) + sx) * 4u;
                    acc[0] += weight * p[0];
                    acc[1] += weight * p[1];
                    acc[2] += weight * p[2];
                    acc[3] += weight * p[3];
                    wsum += weight;
                }
            }
            uint8_t* d = out.bgra.data() + (static_cast<size_t>(dy) * static_cast<size_t>(dw) + dx) * 4u;
            if (wsum > 0.0) {
                for (int c = 0; c < 4; ++c) {
                    const double v = std::lround(acc[c] / wsum);
                    d[c] = static_cast<uint8_t>(std::clamp<double>(v, 0.0, 255.0));
                }
            }
        }
    }
    return out;
}

AssetDiskCache::AssetDiskCache(AssetKind kind, int sizePx, std::wstring dir)
    : kind_(kind), sizePx_(sizePx < 0 ? 0 : sizePx), dir_(dir.empty() ? AssetCacheDir(kind, sizePx) : std::move(dir)) {}

std::wstring AssetDiskCache::FileFor(const std::wstring& key) const {
    if (dir_.empty() || key.empty()) return {};
    return dir_ + L"\\" + AssetCacheKey(key, sizePx_) + ExtensionFor(kind_);
}

bool AssetDiskCache::Load(const std::wstring& key, uint64_t stamp, IconPixels& out) const {
    out.Clear();
    if (stamp == 0) return false;
    const std::wstring file = FileFor(key);
    if (file.empty()) return false;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    const size_t cap = kAssetCacheMaxPixelBytes + kHeaderFixed + kAssetCacheMaxKeyChars * sizeof(wchar_t) + 64;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > static_cast<LONGLONG>(cap)) {
        CloseHandle(h);
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(h);
    if (!ok || read != bytes.size()) return false;

    AssetDiskRecord rec;
    if (!AssetCacheDecode(bytes.data(), bytes.size(), kind_, rec)) return false;
    // 键/尺寸/指纹不符（快捷方式被替换、缩略图 URL 变化）→ 失效重取
    if (rec.sizePx != sizePx_ || rec.stamp != stamp || _wcsicmp(rec.key.c_str(), key.c_str()) != 0) return false;
    out.width = rec.width;
    out.height = rec.height;
    out.bgra = std::move(rec.bgra);
    return true;
}

bool AssetDiskCache::Store(const std::wstring& key, uint64_t stamp, const IconPixels& px) const {
    if (dir_.empty() || stamp == 0) return false;
    std::vector<uint8_t> bytes;
    if (!AssetCacheEncode(kind_, key, sizePx_, stamp, px, bytes)) return false;
    if (!EnsureDirTree(dir_)) return false;
    const std::wstring file = FileFor(key);
    if (file.empty()) return false;
    const std::wstring tmp = file + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                    written == static_cast<DWORD>(bytes.size()) && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

size_t AssetDiskCache::Prune(const std::vector<std::wstring>& keepKeys) const {
    if (dir_.empty()) return 0;
    const std::wstring ext = ExtensionFor(kind_);
    std::vector<std::wstring> keep;
    keep.reserve(keepKeys.size());
    for (const std::wstring& k : keepKeys) keep.push_back(AssetCacheKey(k, sizePx_) + ext);

    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW((dir_ + L"\\*" + ext).c_str(), &fd);
    if (f == INVALID_HANDLE_VALUE) return 0;
    size_t removed = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        bool wanted = false;
        for (const std::wstring& k : keep) {
            if (_wcsicmp(k.c_str(), fd.cFileName) == 0) {
                wanted = true;
                break;
            }
        }
        if (!wanted && DeleteFileW((dir_ + L"\\" + fd.cFileName).c_str())) ++removed;
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return removed;
}

size_t AssetMemoryCache::KeyHash::operator()(const Key& k) const noexcept {
    size_t h = std::hash<std::wstring>{}(k.name);
    h ^= static_cast<size_t>(k.sizePx) * 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h ^= static_cast<size_t>(k.kind) * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
    return h;
}

AssetMemoryCache::AssetMemoryCache(size_t maxBytes, size_t maxEntries)
    : maxBytes_(maxBytes), maxEntries_(maxEntries) {}

void AssetMemoryCache::StoreLocked(const Key& k, uint64_t stamp, const IconPixels& px) {
    if (px.empty()) return;
    const size_t cost = px.bgra.size() + sizeof(Entry) + k.name.size() * sizeof(wchar_t);
    if (cost > maxBytes_) return;  // 单条超过总预算：不缓存
    auto it = entries_.find(k);
    if (it != entries_.end()) {
        const size_t oldCost = it->second.px.bgra.size() + sizeof(Entry) + k.name.size() * sizeof(wchar_t);
        bytes_ = bytes_ > oldCost ? bytes_ - oldCost : 0;
        it->second.stamp = stamp;
        it->second.px = px;
        it->second.lastUse = ++clock_;
        bytes_ += cost;
    } else {
        Entry e;
        e.stamp = stamp;
        e.px = px;
        e.lastUse = ++clock_;
        entries_.emplace(k, std::move(e));
        bytes_ += cost;
    }
    EvictLocked();
}

void AssetMemoryCache::EvictLocked() {
    while (!entries_.empty() && (entries_.size() > maxEntries_ || bytes_ > maxBytes_)) {
        auto oldest = entries_.begin();
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (it->second.lastUse < oldest->second.lastUse) oldest = it;
        }
        bytes_ -= oldest->second.px.bgra.size() + sizeof(Entry) + oldest->first.name.size() * sizeof(wchar_t);
        entries_.erase(oldest);
    }
}

AssetHit AssetMemoryCache::Load(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, IconPixels& out,
                                const AssetDiskCache* disk) {
    out.Clear();
    const Key k{kind, key, sizePx};
    {
        std::lock_guard lk(mutex_);
        auto it = entries_.find(k);
        if (it != entries_.end() && it->second.stamp == stamp && !it->second.px.empty()) {
            out = it->second.px;
            it->second.lastUse = ++clock_;
            ++memoryHits_;
            return AssetHit::Memory;
        }
    }
    if (disk && stamp != 0) {
        IconPixels loaded;
        if (disk->Load(key, stamp, loaded) && !loaded.empty()) {
            out = std::move(loaded);
            {
                std::lock_guard lk(mutex_);
                ++diskHits_;
            }
            Store(kind, key, sizePx, stamp, out, nullptr);  // 回填内存 LRU
            return AssetHit::Disk;
        }
    }
    {
        std::lock_guard lk(mutex_);
        ++misses_;
    }
    return AssetHit::Miss;
}

void AssetMemoryCache::Store(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp,
                             const IconPixels& px, const AssetDiskCache* disk) {
    if (key.empty() || px.empty()) return;
    {
        std::lock_guard lk(mutex_);
        StoreLocked(Key{kind, key, sizePx}, stamp, px);
    }
    if (disk && stamp != 0) disk->Store(key, stamp, px);
}

bool AssetMemoryCache::Peek(AssetKind kind, const std::wstring& key, int sizePx, uint64_t stamp, IconPixels& out) {
    out.Clear();
    std::lock_guard lk(mutex_);
    auto it = entries_.find(Key{kind, key, sizePx});
    if (it == entries_.end() || it->second.stamp != stamp || it->second.px.empty()) return false;
    out = it->second.px;
    it->second.lastUse = ++clock_;
    return true;
}

void AssetMemoryCache::Clear() {
    std::lock_guard lk(mutex_);
    entries_.clear();
    bytes_ = 0;
    memoryHits_ = diskHits_ = misses_ = 0;
}

void AssetMemoryCache::SetLimits(size_t maxBytes, size_t maxEntries) {
    std::lock_guard lk(mutex_);
    maxBytes_ = maxBytes;
    maxEntries_ = maxEntries == 0 ? 1 : maxEntries;
    EvictLocked();
}

size_t AssetMemoryCache::bytes() const {
    std::lock_guard lk(mutex_);
    return bytes_;
}

size_t AssetMemoryCache::entryCount() const {
    std::lock_guard lk(mutex_);
    return entries_.size();
}

size_t AssetMemoryCache::memoryHits() const {
    std::lock_guard lk(mutex_);
    return memoryHits_;
}

size_t AssetMemoryCache::diskHits() const {
    std::lock_guard lk(mutex_);
    return diskHits_;
}

size_t AssetMemoryCache::misses() const {
    std::lock_guard lk(mutex_);
    return misses_;
}

AssetMemoryCache& SharedAssetCache() {
    static AssetMemoryCache shared;
    return shared;
}

}  // namespace xs
