#pragma once

#include <string>
#include <vector>

namespace xs {

struct OnlineWallpaper {
    long long id = 0;
    std::wstring title;
    std::wstring thumbUrl;
    std::wstring fullUrl;
    std::wstring dl4kUrl;  // 网站 4K 原图下载签名链接（?xianer_vip=ID&k=...，空 = 没配置 4K 原图）
    int width = 0;
    int height = 0;
};

struct LibraryPage {
    int page = 0;
    int pages = 0;
    int total = 0;
    // 今日 4K 原图 / 直链下载次数（网站同一张计数表）：left < 0 = 服务端未提供
    int quotaLeft = -1;
    int quotaLimit = 0;
    std::wstring quotaMsg;
    std::wstring quotaVipUrl;
    std::vector<OnlineWallpaper> items;
};

// 壁纸库基地址：默认 https://xianer.vip；环境变量 XIANER_LIBRARY_BASE 可改写（本地联调/测试用）。
std::wstring LibraryBaseUrl();

// GET <base>/wp-json/xianer/v1/wallpapers?page=&per=&sort=&orientation=landscape[&featured=1][&q=]
// query 为标题搜索关键词（可选，UTF-8 百分号转义）；featured=true 时请求后台配置的首页轮播列表。
std::wstring BuildLibraryUrl(const std::wstring& baseUrl, int page, int perPage, const std::wstring& sort,
                             const std::wstring& query = L"", bool featured = false);

// 解析上面接口的 JSON：{ page, pages, total, quota: { left, limit, msg, vip },
//   items: [{ id, title, thumb, full, width, height, dl4k }] }
bool ParseLibraryPage(const std::string& json, LibraryPage& out, std::wstring* error = nullptr);

}  // namespace xs
