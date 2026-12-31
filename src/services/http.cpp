#include "services/http.h"

#include <windows.h>

#include <winhttp.h>

#include <cstdio>

#include "platform/log.h"

namespace xs {
namespace {

struct ParsedUrl {
    bool https = false;
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
};

bool ParseUrl(const std::wstring& url, ParsedUrl& out) {
    std::wstring rest;
    if (url.rfind(L"https://", 0) == 0) {
        out.https = true;
        out.port = INTERNET_DEFAULT_HTTPS_PORT;
        rest = url.substr(8);
    } else if (url.rfind(L"http://", 0) == 0) {
        out.https = false;
        out.port = INTERNET_DEFAULT_HTTP_PORT;
        rest = url.substr(7);
    } else {
        return false;
    }
    const size_t slash = rest.find(L'/');
    std::wstring authority = slash == std::wstring::npos ? rest : rest.substr(0, slash);
    out.path = slash == std::wstring::npos ? L"/" : rest.substr(slash);
    const size_t colon = authority.find(L':');
    if (colon != std::wstring::npos) {
        out.host = authority.substr(0, colon);
        out.port = static_cast<INTERNET_PORT>(_wtoi(authority.substr(colon + 1).c_str()));
    } else {
        out.host = authority;
    }
    return !out.host.empty();
}

}  // namespace

HttpResult HttpGet(const std::wstring& url, size_t maxBytes, const std::atomic<bool>* cancel) {
    HttpResult result;
    ParsedUrl parsed;
    if (!ParseUrl(url, parsed)) {
        result.error = L"无效的地址";
        return result;
    }

    HINTERNET session = WinHttpOpen(L"XianerShell/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"XianerShell/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        result.error = L"无法初始化网络";
        return result;
    }
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 15000);

    HINTERNET connect = WinHttpConnect(session, parsed.host.c_str(), parsed.port, 0);
    if (!connect) {
        result.error = L"无法连接服务器";
        WinHttpCloseHandle(session);
        return result;
    }

    const DWORD flags = parsed.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", parsed.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
        result.error = L"无法创建请求";
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return result;
    }
    // 允许跟随常见的重定向（例如 http→https）
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect));

    do {
        if (cancel && cancel->load()) {
            result.error = L"已取消";
            break;
        }
        if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
            result.error = L"发送请求失败";
            break;
        }
        if (!WinHttpReceiveResponse(request, nullptr)) {
            result.error = L"读取响应失败";
            break;
        }

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
            result.error = L"无法获取状态码";
            break;
        }
        result.status = static_cast<int>(status);

        std::string body;
        bool tooLarge = false;
        for (;;) {
            if (cancel && cancel->load()) {
                result.error = L"已取消";
                break;
            }
            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(request, &available)) {
                result.error = L"读取数据失败";
                break;
            }
            if (available == 0) break;
            const size_t old = body.size();
            if (old + available > maxBytes) {
                tooLarge = true;
                break;
            }
            body.resize(old + available);
            DWORD got = 0;
            if (!WinHttpReadData(request, body.data() + old, available, &got)) {
                body.resize(old);
                result.error = L"读取数据失败";
                break;
            }
            body.resize(old + got);
        }
        if (tooLarge) {
            result.error = L"响应数据过大";
            break;
        }
        if (result.error.empty()) {
            result.body = std::move(body);
            result.ok = true;
        }
    } while (false);

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return result;
}

}  // namespace xs
