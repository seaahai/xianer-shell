#include "services/account.h"

#include <windows.h>

#include <wincred.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <utility>

#include "core/json.h"
#include "core/utf.h"
#include "platform/log.h"
#include "services/http.h"
#include "services/online_library.h"

namespace xs {
namespace {

constexpr wchar_t kCredTarget[] = L"XianerShell/account-token";
constexpr wchar_t kCredUser[] = L"xianer-token";
constexpr size_t kMaxApiBytes = 64 * 1024;

long long NowUnix() {
    return static_cast<long long>(std::chrono::duration_cast<std::chrono::seconds>(
                                      std::chrono::system_clock::now().time_since_epoch())
                                      .count());
}

bool ReadString(const JsonValue& obj, const char* key, std::wstring& out) {
    const JsonValue* v = obj.Find(key);
    if (!v || !v->is_string()) return false;
    out = WideFromUtf8(v->as_string());
    return true;
}

bool ReadNumber(const JsonValue& obj, const char* key, double& out) {
    const JsonValue* v = obj.Find(key);
    if (!v || !v->is_number()) return false;
    out = v->as_number();
    return true;
}

}  // namespace

std::wstring AccountBaseUrl() { return LibraryBaseUrl(); }

std::wstring BuildDeviceCodeUrl(const std::wstring& base) { return base + L"/wp-json/xianer/v1/device/code"; }
std::wstring BuildDeviceTokenUrl(const std::wstring& base) { return base + L"/wp-json/xianer/v1/device/token"; }
std::wstring BuildMeUrl(const std::wstring& base) { return base + L"/wp-json/xianer/v1/me"; }
std::wstring BuildRevokeUrl(const std::wstring& base) { return base + L"/wp-json/xianer/v1/device/revoke"; }

std::wstring BuildBrowserUrl(const std::wstring& verificationUri, const std::wstring& userCode) {
    if (verificationUri.empty()) return {};
    if (verificationUri.find(L"code=") != std::wstring::npos) return verificationUri;
    if (userCode.empty()) return verificationUri;
    return verificationUri + (verificationUri.find(L'?') == std::wstring::npos ? L"?code=" : L"&code=") + userCode;
}

bool IsAccountVip(int vipLevel, long long vipExpire, long long nowUnix) {
    if (vipLevel <= 0) return false;
    return vipExpire == 0 || vipExpire > nowUnix;
}

bool ParseDeviceLogin(const std::string& json, DeviceLogin& out, std::wstring* error) {
    JsonValue root;
    std::string perr;
    if (!JsonValue::Parse(json, root, &perr) || !root.is_object()) {
        if (error) *error = L"登录服务返回了无法解析的数据";
        return false;
    }
    DeviceLogin login;
    std::wstring verification;
    if (!ReadString(root, "device_code", login.deviceCode) || login.deviceCode.empty() ||
        !ReadString(root, "user_code", login.userCode) || login.userCode.empty() ||
        !ReadString(root, "verification_uri", verification) || verification.empty()) {
        if (error) *error = L"登录服务返回的数据缺少必要字段";
        return false;
    }
    double interval = 5.0;
    double expires = 600.0;
    ReadNumber(root, "interval", interval);
    ReadNumber(root, "expires_in", expires);
    login.intervalSec = static_cast<int>(std::clamp(interval, 1.0, 60.0));
    login.expiresInSec = static_cast<int>(std::clamp(expires, 30.0, 3600.0));
    login.browserUrl = BuildBrowserUrl(verification, login.userCode);
    out = std::move(login);
    return true;
}

bool ParseDevicePoll(const std::string& json, DevicePollResult& out, std::wstring* error) {
    JsonValue root;
    std::string perr;
    if (!JsonValue::Parse(json, root, &perr) || !root.is_object()) {
        if (error) *error = L"登录服务返回了无法解析的数据";
        return false;
    }
    std::wstring status;
    if (!ReadString(root, "status", status)) {
        if (error) *error = L"登录状态缺失";
        return false;
    }
    DevicePollResult result;
    if (status == L"pending") {
        result.status = DevicePollStatus::Pending;
    } else if (status == L"approved") {
        result.status = DevicePollStatus::Approved;
        if (!ReadString(root, "token", result.token) || result.token.empty()) {
            if (error) *error = L"登录成功但未返回令牌";
            return false;
        }
    } else if (status == L"expired") {
        result.status = DevicePollStatus::Expired;
    } else if (status == L"denied") {
        result.status = DevicePollStatus::Denied;
    } else {
        if (error) *error = L"未知的登录状态：" + status;
        return false;
    }
    out = std::move(result);
    return true;
}

bool ParseMe(const std::string& json, AccountInfo& out, std::wstring* error) {
    JsonValue root;
    std::string perr;
    if (!JsonValue::Parse(json, root, &perr) || !root.is_object()) {
        if (error) *error = L"账号信息无法解析";
        return false;
    }
    AccountInfo info;
    double id = 0.0;
    if (!ReadNumber(root, "id", id) || id <= 0.0) {
        if (error) *error = L"账号信息缺少用户 ID";
        return false;
    }
    info.userId = static_cast<long long>(id);
    if (!ReadString(root, "name", info.name) || info.name.empty()) {
        if (!ReadString(root, "display_name", info.name)) info.name = L"用户 " + std::to_wstring(info.userId);
    }
    if (info.name.size() > 64) info.name.resize(64);
    double level = 0.0;
    double expire = 0.0;
    ReadNumber(root, "vip_level", level);
    ReadNumber(root, "vip_expire", expire);
    info.vipLevel = static_cast<int>(std::clamp(level, 0.0, 9.0));
    info.vipExpire = expire > 0.0 ? static_cast<long long>(expire) : 0;
    info.vip = IsAccountVip(info.vipLevel, info.vipExpire, NowUnix());
    out = std::move(info);
    return true;
}

// ---------------------------------------------------------------------------
// 凭据管理器
// ---------------------------------------------------------------------------

bool SaveAccountToken(const std::wstring& token) {
    if (token.empty()) return false;
    const std::string utf8 = Utf8FromWide(token);
    if (utf8.empty() || utf8.size() > 2400) return false;
    CREDENTIALW cred{};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = const_cast<LPWSTR>(kCredTarget);
    cred.CredentialBlobSize = static_cast<DWORD>(utf8.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(utf8.data()));
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    cred.UserName = const_cast<LPWSTR>(kCredUser);
    const BOOL ok = CredWriteW(&cred, 0);
    if (!ok) log::Line(L"Account: CredWrite failed: %lu", GetLastError());
    return ok != FALSE;
}

std::wstring LoadAccountToken() {
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(kCredTarget, CRED_TYPE_GENERIC, 0, &cred) || !cred) return {};
    std::wstring token;
    if (cred->CredentialBlob && cred->CredentialBlobSize > 0) {
        token = WideFromUtf8(std::string(reinterpret_cast<const char*>(cred->CredentialBlob),
                                         cred->CredentialBlobSize));
    }
    CredFree(cred);
    return token;
}

bool DeleteAccountToken() {
    if (CredDeleteW(kCredTarget, CRED_TYPE_GENERIC, 0)) return true;
    const DWORD err = GetLastError();
    return err == ERROR_NOT_FOUND;
}

// ---------------------------------------------------------------------------
// 网络请求（阻塞）
// ---------------------------------------------------------------------------

bool RequestDeviceLogin(const std::wstring& base, DeviceLogin& out, std::wstring& error) {
    HttpOptions opts;
    opts.method = L"POST";
    opts.content_type = L"application/json; charset=utf-8";
    opts.body = "{}";
    const HttpResult r = HttpRequest(BuildDeviceCodeUrl(base), opts, kMaxApiBytes);
    if (!r.ok) {
        error = r.error.empty() ? L"无法连接登录服务" : r.error;
        return false;
    }
    if (r.status == 404) {
        error = L"站点尚未启用设备登录接口（HTTP 404）";
        return false;
    }
    if (r.status != 200) {
        error = L"登录服务返回 HTTP " + std::to_wstring(r.status);
        return false;
    }
    std::wstring perr;
    if (!ParseDeviceLogin(r.body, out, &perr)) {
        error = perr.empty() ? L"登录服务响应异常" : perr;
        return false;
    }
    return true;
}

DevicePollResult RequestDevicePoll(const std::wstring& base, const std::wstring& deviceCode) {
    DevicePollResult result;
    JsonValue body = JsonValue::MakeObject();
    body["device_code"] = JsonValue(Utf8FromWide(deviceCode));
    const HttpResult r = HttpPostJson(BuildDeviceTokenUrl(base), body.Dump(0), kMaxApiBytes);
    if (!r.ok) {
        result.status = DevicePollStatus::Error;
        result.error = r.error.empty() ? L"无法连接登录服务" : r.error;
        return result;
    }
    if (r.status != 200) {
        result.status = DevicePollStatus::Error;
        result.error = L"登录服务返回 HTTP " + std::to_wstring(r.status);
        return result;
    }
    std::wstring perr;
    if (!ParseDevicePoll(r.body, result, &perr)) {
        result.status = DevicePollStatus::Error;
        result.error = perr.empty() ? L"登录响应异常" : perr;
    }
    return result;
}

bool RequestMe(const std::wstring& base, const std::wstring& token, AccountInfo& out, std::wstring& error,
               bool* invalidToken) {
    if (invalidToken) *invalidToken = false;
    HttpOptions opts;
    opts.bearer = token;
    const HttpResult r = HttpRequest(BuildMeUrl(base), opts, kMaxApiBytes);
    if (!r.ok) {
        error = r.error.empty() ? L"无法连接服务器" : r.error;
        return false;
    }
    if (r.status == 401 || r.status == 403) {
        if (invalidToken) *invalidToken = true;
        error = L"登录已过期，请重新登录";
        return false;
    }
    if (r.status != 200) {
        error = L"服务器返回 HTTP " + std::to_wstring(r.status);
        return false;
    }
    std::wstring perr;
    if (!ParseMe(r.body, out, &perr)) {
        error = perr.empty() ? L"账号信息异常" : perr;
        return false;
    }
    return true;
}

bool RequestRevoke(const std::wstring& base, const std::wstring& token) {
    HttpOptions opts;
    opts.method = L"POST";
    opts.content_type = L"application/json; charset=utf-8";
    opts.bearer = token;
    opts.body = "{}";
    const HttpResult r = HttpRequest(BuildRevokeUrl(base), opts, kMaxApiBytes);
    return r.ok && r.status == 200;
}

}  // namespace xs
