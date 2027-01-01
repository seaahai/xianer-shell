#include "services/online_library.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>

#include "core/json.h"
#include "core/utf.h"

namespace xs {
namespace {

constexpr wchar_t kDefaultBase[] = L"https://xianer.vip";
constexpr wchar_t kEndpoint[] = L"/wp-json/xianer/v1/wallpapers";

std::wstring UrlEncodeAscii(const std::wstring& value) {
    // sort 等参数都是白名单小写字母，这里只做保守转义
    std::wstring out;
    for (const wchar_t c : value) {
        if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_' ||
            c == L'-') {
            out.push_back(c);
        } else {
            wchar_t buf[8]{};
            _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%%%02X", static_cast<unsigned>(c) & 0xFF);
            out += buf;
        }
    }
    return out;
}

std::wstring UrlEncodeUtf8Query(const std::wstring& value) {
    // 搜索关键词可能是中文：按 UTF-8 字节做百分号转义
    const std::string bytes = Utf8FromWide(value);
    std::wstring out;
    for (const unsigned char c : bytes) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
            c == '.' || c == '~') {
            out.push_back(static_cast<wchar_t>(c));
        } else {
            wchar_t buf[8]{};
            _snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%%%02X", static_cast<unsigned>(c));
            out += buf;
        }
    }
    return out;
}

}  // namespace

std::wstring LibraryBaseUrl() {
    wchar_t buf[512]{};
    const DWORD n = GetEnvironmentVariableW(L"XIANER_LIBRARY_BASE", buf, ARRAYSIZE(buf));
    std::wstring base = (n > 0 && n < ARRAYSIZE(buf)) ? std::wstring(buf, n) : std::wstring(kDefaultBase);
    while (!base.empty() && base.back() == L'/') base.pop_back();
    return base;
}

std::wstring BuildLibraryUrl(const std::wstring& baseUrl, int page, int perPage, const std::wstring& sort,
                             const std::wstring& query, bool featured) {
    std::wstring url = baseUrl + kEndpoint;
    wchar_t queryBuf[160]{};
    _snwprintf_s(queryBuf, _countof(queryBuf), _TRUNCATE, L"?page=%d&per=%d&sort=", page < 1 ? 1 : page, perPage);
    url += queryBuf;
    url += UrlEncodeAscii(sort);
    url += L"&orientation=landscape";
    if (featured) url += L"&featured=1";
    if (!query.empty()) {
        url += L"&q=";
        url += UrlEncodeUtf8Query(query);
    }
    return url;
}

bool ParseLibraryPage(const std::string& json, LibraryPage& out, std::wstring* error) {
    std::string parseError;
    JsonValue root;
    if (!JsonValue::Parse(json, root, &parseError)) {
        if (error) *error = L"返回内容不是合法 JSON";
        return false;
    }
    if (!root.is_object()) {
        if (error) *error = L"返回内容格式不正确";
        return false;
    }

    LibraryPage page;
    if (const JsonValue* v = root.Find("page"); v && v->is_number()) page.page = static_cast<int>(v->as_number());
    if (const JsonValue* v = root.Find("pages"); v && v->is_number()) page.pages = static_cast<int>(v->as_number());
    if (const JsonValue* v = root.Find("total"); v && v->is_number()) page.total = static_cast<int>(v->as_number());
    if (page.page < 1) page.page = 1;
    if (page.pages < 1) page.pages = 1;

    if (const JsonValue* quota = root.Find("quota"); quota && quota->is_object()) {
        if (const JsonValue* v = quota->Find("left"); v && v->is_number()) page.quotaLeft = static_cast<int>(v->as_number());
        if (const JsonValue* v = quota->Find("limit"); v && v->is_number()) page.quotaLimit = static_cast<int>(v->as_number());
        if (const JsonValue* v = quota->Find("msg"); v && v->is_string()) page.quotaMsg = WideFromUtf8(v->as_string());
        if (const JsonValue* v = quota->Find("vip"); v && v->is_string()) page.quotaVipUrl = WideFromUtf8(v->as_string());
        if (const JsonValue* v = quota->Find("import_left"); v && v->is_number()) {
            page.importLeft = static_cast<int>(v->as_number());
        }
        if (const JsonValue* v = quota->Find("import_limit"); v && v->is_number()) {
            page.importLimit = static_cast<int>(v->as_number());
        }
        if (const JsonValue* v = quota->Find("import_msg"); v && v->is_string()) {
            page.importMsg = WideFromUtf8(v->as_string());
        }
    }

    if (const JsonValue* items = root.Find("items"); items && items->is_array()) {
        for (const JsonValue& entry : items->items()) {
            if (!entry.is_object()) continue;
            const JsonValue* id = entry.Find("id");
            const JsonValue* full = entry.Find("full");
            if (!id || !id->is_number() || !full || !full->is_string() || full->as_string().empty()) continue;

            OnlineWallpaper w;
            w.id = static_cast<long long>(id->as_number());
            w.fullUrl = WideFromUtf8(full->as_string());
            if (const JsonValue* title = entry.Find("title"); title && title->is_string()) {
                w.title = WideFromUtf8(title->as_string());
            }
            if (const JsonValue* thumb = entry.Find("thumb"); thumb && thumb->is_string() && !thumb->as_string().empty()) {
                w.thumbUrl = WideFromUtf8(thumb->as_string());
            } else {
                w.thumbUrl = w.fullUrl;
            }
            if (const JsonValue* dl = entry.Find("dl4k"); dl && dl->is_string()) {
                w.dl4kUrl = WideFromUtf8(dl->as_string());
            }
            if (const JsonValue* v = entry.Find("width"); v && v->is_number()) w.width = static_cast<int>(v->as_number());
            if (const JsonValue* v = entry.Find("height"); v && v->is_number()) w.height = static_cast<int>(v->as_number());
            page.items.push_back(std::move(w));
        }
    }

    out = std::move(page);
    return true;
}

std::wstring BuildImportUrl(const std::wstring& baseUrl) { return baseUrl + kEndpoint + L"/import"; }

bool ParseImportResult(const std::string& json, ImportResult& out, std::wstring* error) {
    std::string parseError;
    JsonValue root;
    if (!JsonValue::Parse(json, root, &parseError)) {
        if (error) *error = L"返回内容不是合法 JSON";
        return false;
    }
    if (!root.is_object()) {
        if (error) *error = L"返回内容格式不正确";
        return false;
    }
    ImportResult res;
    if (const JsonValue* v = root.Find("ok"); v && v->is_bool()) res.ok = v->as_bool();
    if (const JsonValue* v = root.Find("url"); v && v->is_string()) res.url = WideFromUtf8(v->as_string());
    if (const JsonValue* v = root.Find("left"); v && v->is_number()) res.left = static_cast<int>(v->as_number());
    if (const JsonValue* v = root.Find("limit"); v && v->is_number()) res.limit = static_cast<int>(v->as_number());
    if (const JsonValue* v = root.Find("msg"); v && v->is_string()) res.msg = WideFromUtf8(v->as_string());
    out = std::move(res);
    return true;
}

}  // namespace xs
