#pragma once

#include <atomic>
#include <string>

namespace xs {

// 最小 WinHTTP 客户端（只支持 http/https，整包读入内存，带大小上限与协作式取消）。
// 阻塞调用：只能在工作线程使用。
struct HttpResult {
    bool ok = false;
    int status = 0;
    std::string body;
    std::wstring error;
};

// 额外请求选项：方法（GET/POST）、JSON 请求体、Bearer 令牌。
struct HttpOptions {
    std::wstring method = L"GET";
    std::wstring content_type;  // 例如 L"application/json; charset=utf-8"
    std::wstring bearer;        // 非空时附加 Authorization: Bearer <token>
    std::string body;           // POST/PUT 的请求体
};

HttpResult HttpRequest(const std::wstring& url, const HttpOptions& options, size_t maxBytes,
                       const std::atomic<bool>* cancel = nullptr);

inline HttpResult HttpGet(const std::wstring& url, size_t maxBytes, const std::atomic<bool>* cancel = nullptr) {
    return HttpRequest(url, HttpOptions{}, maxBytes, cancel);
}

inline HttpResult HttpPostJson(const std::wstring& url, const std::string& json, size_t maxBytes,
                               const std::atomic<bool>* cancel = nullptr, const std::wstring& bearer = {}) {
    HttpOptions options;
    options.method = L"POST";
    options.content_type = L"application/json; charset=utf-8";
    options.body = json;
    options.bearer = bearer;
    return HttpRequest(url, options, maxBytes, cancel);
}

}  // namespace xs
