#pragma once

#include <string>
#include <vector>

namespace xs {

struct OnlineWallpaper {
    long long id = 0;
    std::wstring title;
    std::wstring thumbUrl;
    std::wstring fullUrl;
    int width = 0;
    int height = 0;
};

struct LibraryPage {
    int page = 0;
    int pages = 0;
    int total = 0;
    std::vector<OnlineWallpaper> items;
};

// 壁纸库基地址：默认 https://xianer.vip；环境变量 XIANER_LIBRARY_BASE 可改写（本地联调/测试用）。
std::wstring LibraryBaseUrl();

// GET <base>/wp-json/xianer/v1/wallpapers?page=&per=&sort=&orientation=landscape[&featured=1][&q=]
// query 为标题搜索关键词（可选，UTF-8 百分号转义）；featured=true 时请求后台配置的首页轮播列表。
std::wstring BuildLibraryUrl(const std::wstring& baseUrl, int page, int perPage, const std::wstring& sort,
                             const std::wstring& query = L"", bool featured = false);

// 解析上面接口的 JSON：{ page, pages, total, items: [{ id, title, thumb, full, width, height }] }
bool ParseLibraryPage(const std::string& json, LibraryPage& out, std::wstring* error = nullptr);

}  // namespace xs
