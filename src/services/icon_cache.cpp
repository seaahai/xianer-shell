#include "services/icon_cache.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <utility>

#include "platform/paths.h"

namespace xs {
namespace {

constexpr char kMagic[4] = {'X', 'L', 'I', 'C'};
// magic(4) + version(4) + width(4) + height(4) + stamp(8) + pathChars(4)
constexpr size_t kHeaderFixed = 4 + 4 + 4 + 4 + 8 + 4;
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

}  // namespace

uint64_t IconCacheStamp(const std::wstring& sourcePath) {
    if (sourcePath.empty()) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(sourcePath.c_str(), GetFileExInfoStandard, &fad)) return 0;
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

std::wstring IconCacheKey(const std::wstring& sourcePath) {
    uint64_t h = 14695981039346656037ull;
    for (wchar_t c : sourcePath) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (c == L'/') c = L'\\';
        h ^= static_cast<uint64_t>(static_cast<uint16_t>(c));
        h *= 1099511628211ull;
    }
    return ToHex64(h);
}

std::wstring IconCacheDir() {
    const std::wstring app = paths::AppDataDir();
    if (app.empty()) return {};
    return app + L"\\cache\\launchpad\\icons";
}

bool IconCacheEncode(const std::wstring& sourcePath, uint64_t stamp, const IconPixels& px,
                     std::vector<uint8_t>& out) {
    out.clear();
    if (sourcePath.empty() || sourcePath.size() > kIconCacheMaxPathChars || stamp == 0) return false;
    if (px.empty()) return false;
    if (px.width > static_cast<int>(kIconCacheMaxDim) || px.height > static_cast<int>(kIconCacheMaxDim)) return false;
    const size_t pixelBytes =
        static_cast<size_t>(px.width) * static_cast<size_t>(px.height) * 4u;
    if (px.bgra.size() != pixelBytes || pixelBytes > kIconCacheMaxPixelBytes) return false;

    const size_t pathBytes = sourcePath.size() * sizeof(wchar_t);
    out.reserve(kHeaderFixed + pathBytes + kPixelBytesField + pixelBytes);
    out.insert(out.end(), kMagic, kMagic + 4);
    PutU32(out, kIconCacheVersion);
    PutU32(out, static_cast<uint32_t>(px.width));
    PutU32(out, static_cast<uint32_t>(px.height));
    PutU64(out, stamp);
    PutU32(out, static_cast<uint32_t>(sourcePath.size()));
    const auto* raw = reinterpret_cast<const uint8_t*>(sourcePath.data());
    out.insert(out.end(), raw, raw + pathBytes);
    PutU32(out, static_cast<uint32_t>(pixelBytes));
    out.insert(out.end(), px.bgra.begin(), px.bgra.end());
    return true;
}

bool IconCacheDecode(const uint8_t* data, size_t size, IconCacheRecord& out) {
    out = IconCacheRecord{};
    if (!data || size < kHeaderFixed + kPixelBytesField) return false;
    if (std::memcmp(data, kMagic, 4) != 0) return false;
    if (GetU32(data + 4) != kIconCacheVersion) return false;
    const uint32_t w = GetU32(data + 8);
    const uint32_t h = GetU32(data + 12);
    if (w == 0 || h == 0 || w > kIconCacheMaxDim || h > kIconCacheMaxDim) return false;
    const uint64_t stamp = GetU64(data + 16);
    if (stamp == 0) return false;
    const uint32_t pathChars = GetU32(data + 24);
    if (pathChars == 0 || pathChars > kIconCacheMaxPathChars) return false;
    const size_t pathBytes = static_cast<size_t>(pathChars) * sizeof(wchar_t);
    const size_t afterPath = kHeaderFixed + pathBytes;
    if (size < afterPath + kPixelBytesField) return false;
    const uint32_t pixelBytes = GetU32(data + afterPath);
    const size_t expected = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    if (pixelBytes != expected || pixelBytes > kIconCacheMaxPixelBytes) return false;
    if (size != afterPath + kPixelBytesField + pixelBytes) return false;

    out.width = static_cast<int>(w);
    out.height = static_cast<int>(h);
    out.stamp = stamp;
    out.sourcePath.assign(reinterpret_cast<const wchar_t*>(data + kHeaderFixed), pathChars);
    const uint8_t* pixels = data + afterPath + kPixelBytesField;
    out.bgra.assign(pixels, pixels + pixelBytes);
    return true;
}

IconDiskCache::IconDiskCache(std::wstring dir) : dir_(std::move(dir)) {}

std::wstring IconDiskCache::FileFor(const std::wstring& sourcePath) const {
    if (dir_.empty() || sourcePath.empty()) return {};
    return dir_ + L"\\" + IconCacheKey(sourcePath) + L".bin";
}

bool IconDiskCache::Load(const std::wstring& sourcePath, uint64_t stamp, IconPixels& out) const {
    out.Clear();
    if (stamp == 0) return false;
    const std::wstring file = FileFor(sourcePath);
    if (file.empty()) return false;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    const size_t cap = kIconCacheMaxPixelBytes + kHeaderFixed + kIconCacheMaxPathChars * sizeof(wchar_t) + 64;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > static_cast<LONGLONG>(cap)) {
        CloseHandle(h);
        return false;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz.QuadPart));
    DWORD read = 0;
    const BOOL ok = ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    CloseHandle(h);
    if (!ok || read != bytes.size()) return false;

    IconCacheRecord rec;
    if (!IconCacheDecode(bytes.data(), bytes.size(), rec)) return false;
    // 源路径或指纹不一致（快捷方式被修改/替换）→ 缓存失效，重新提取
    if (rec.stamp != stamp || _wcsicmp(rec.sourcePath.c_str(), sourcePath.c_str()) != 0) return false;
    out.width = rec.width;
    out.height = rec.height;
    out.bgra = std::move(rec.bgra);
    return true;
}

bool IconDiskCache::Store(const std::wstring& sourcePath, uint64_t stamp, const IconPixels& px) const {
    if (dir_.empty() || stamp == 0) return false;
    std::vector<uint8_t> bytes;
    if (!IconCacheEncode(sourcePath, stamp, px, bytes)) return false;
    if (!EnsureDirTree(dir_)) return false;
    const std::wstring file = FileFor(sourcePath);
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

size_t IconDiskCache::Prune(const std::vector<std::wstring>& keepPaths) const {
    if (dir_.empty()) return 0;
    std::vector<std::wstring> keep;
    keep.reserve(keepPaths.size());
    for (const std::wstring& p : keepPaths) keep.push_back(IconCacheKey(p) + L".bin");

    WIN32_FIND_DATAW fd{};
    HANDLE f = FindFirstFileW((dir_ + L"\\*.bin").c_str(), &fd);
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

}  // namespace xs
