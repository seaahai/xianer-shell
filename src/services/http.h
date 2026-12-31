#pragma once

#include <atomic>
#include <string>

namespace xs {

// 最小 WinHTTP GET（只支持 http/https，整包读入内存，带大小上限与协作式取消）。
// 阻塞调用：只能在工作线程使用。
struct HttpResult {
    bool ok = false;
    int status = 0;
    std::string body;
    std::wstring error;
};

HttpResult HttpGet(const std::wstring& url, size_t maxBytes, const std::atomic<bool>* cancel = nullptr);

}  // namespace xs
