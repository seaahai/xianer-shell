#pragma once

#include <string>

namespace xs {

// 账号（xianer.vip 设备码登录）：
//   1) 客户端 POST /wp-json/xianer/v1/device/code 拿到 device_code + user_code；
//   2) 用系统浏览器打开验证页，用户登录站点并确认授权；
//   3) 客户端轮询 POST /wp-json/xianer/v1/device/token，批准后一次性取回令牌；
//   4) 令牌只存 Windows 凭据管理器（CredWriteW，通用凭据），GET /me 取显示名与会员状态。
//
// 本文件同时包含可单测的纯函数（URL 构造、响应解析）与阻塞的网络/凭据调用（只能在工作线程调用）。

struct AccountInfo {
    long long userId = 0;
    std::wstring name;
    int vipLevel = 0;       // 0 普通用户 / 1 VIP / 2 SVIP
    long long vipExpire = 0;  // 到期 Unix 秒；0 = 永久或非会员（配合 vipLevel）
    bool vip = false;       // 按当前时间判断的有效会员
};

struct DeviceLogin {
    std::wstring deviceCode;
    std::wstring userCode;      // 形如 ABCD-EFGH，给用户核对
    std::wstring browserUrl;    // 用系统浏览器打开的地址（已带 code 参数）
    int intervalSec = 5;
    int expiresInSec = 600;
};

enum class DevicePollStatus { Pending, Approved, Expired, Denied, Error };

struct DevicePollResult {
    DevicePollStatus status = DevicePollStatus::Error;
    std::wstring token;
    std::wstring error;
};

// 站点根地址：与壁纸库共用 XIANER_LIBRARY_BASE 覆盖，默认 https://xianer.vip
std::wstring AccountBaseUrl();
std::wstring BuildDeviceCodeUrl(const std::wstring& base);
std::wstring BuildDeviceTokenUrl(const std::wstring& base);
std::wstring BuildMeUrl(const std::wstring& base);
std::wstring BuildRevokeUrl(const std::wstring& base);
// 把 user_code 作为 code 查询参数拼到验证页地址上（已有 code= 时原样返回）
std::wstring BuildBrowserUrl(const std::wstring& verificationUri, const std::wstring& userCode);

bool ParseDeviceLogin(const std::string& json, DeviceLogin& out, std::wstring* error = nullptr);
bool ParseDevicePoll(const std::string& json, DevicePollResult& out, std::wstring* error = nullptr);
bool ParseMe(const std::string& json, AccountInfo& out, std::wstring* error = nullptr);
// 会员是否有效：等级 > 0 且（永久 或 未过期）
bool IsAccountVip(int vipLevel, long long vipExpire, long long nowUnix);

// 凭据管理器（目标名 XianerShell/account-token）
bool SaveAccountToken(const std::wstring& token);
std::wstring LoadAccountToken();
bool DeleteAccountToken();

// 网络请求（阻塞，工作线程调用）
bool RequestDeviceLogin(const std::wstring& base, DeviceLogin& out, std::wstring& error);
DevicePollResult RequestDevicePoll(const std::wstring& base, const std::wstring& deviceCode);
// 返回 false 时 error 非空；若令牌已失效则 out 保持不变且 invalidToken 置 true
bool RequestMe(const std::wstring& base, const std::wstring& token, AccountInfo& out, std::wstring& error,
               bool* invalidToken = nullptr);
bool RequestRevoke(const std::wstring& base, const std::wstring& token);

}  // namespace xs
