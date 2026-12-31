#include "services/autostart.h"

#include <windows.h>

#include <vector>

namespace xs {
namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

std::wstring Trim(const std::wstring& s) {
    size_t a = 0;
    size_t b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

}  // namespace

std::wstring AutoStartCommandLine(const std::wstring& exePath) {
    if (exePath.empty()) return {};
    // 已经是带引号的命令行就原样返回
    if (exePath.front() == L'"' && exePath.back() == L'"' && exePath.size() >= 2) return exePath;
    return L"\"" + exePath + L"\"";
}

bool AutoStartMatchesExe(const std::wstring& command, const std::wstring& exePath) {
    if (command.empty() || exePath.empty()) return false;
    std::wstring c = Trim(command);
    if (c.size() >= 2 && c.front() == L'"' && c.back() == L'"') {
        c = c.substr(1, c.size() - 2);
    } else {
        // 无引号时只取第一个空白之前的部分（路径里没有空格时才合法）
        const size_t sp = c.find_first_of(L" \t");
        if (sp != std::wstring::npos) c = c.substr(0, sp);
    }
    std::wstring e = Trim(exePath);
    if (e.size() >= 2 && e.front() == L'"' && e.back() == L'"') e = e.substr(1, e.size() - 2);
    if (c.empty() || e.empty()) return false;
    return CompareStringOrdinal(c.c_str(), -1, e.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool IsAutoStartEnabled(const std::wstring& expectedExe, const std::wstring& valueName) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD bytes = 0;
    bool enabled = false;
    if (RegQueryValueExW(key, valueName.c_str(), nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && bytes >= sizeof(wchar_t)) {
        std::vector<wchar_t> buf(bytes / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(key, valueName.c_str(), nullptr, &type, reinterpret_cast<BYTE*>(buf.data()), &bytes) ==
            ERROR_SUCCESS) {
            const std::wstring cmd(buf.data());
            enabled = expectedExe.empty() ? !Trim(cmd).empty() : AutoStartMatchesExe(cmd, expectedExe);
        }
    }
    RegCloseKey(key);
    return enabled;
}

bool SetAutoStartEnabled(bool enabled, const std::wstring& exePath, const std::wstring& valueName) {
    if (enabled && exePath.empty()) return false;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &key,
                        nullptr) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enabled) {
        const std::wstring cmd = AutoStartCommandLine(exePath);
        const DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
        ok = RegSetValueExW(key, valueName.c_str(), 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()), bytes) ==
             ERROR_SUCCESS;
    } else {
        const LONG r = RegDeleteValueW(key, valueName.c_str());
        ok = (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(key);
    return ok;
}

std::wstring CurrentExePath() {
    std::vector<wchar_t> buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size() - 1) return std::wstring(buf.data(), n);
        if (buf.size() >= 32768) return std::wstring(buf.data(), n);
        buf.resize(buf.size() * 2);
    }
}

}  // namespace xs
