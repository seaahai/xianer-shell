#include "platform/paths.h"

#include <windows.h>

#include <knownfolders.h>
#include <shlobj.h>

namespace xs::paths {
namespace {

std::wstring LocalAppData() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(buf, n);

    // 环境变量缺失时退回 Known Folder（首次登录等极少数情况）
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw)) && raw) {
        std::wstring out = raw;
        CoTaskMemFree(raw);
        return out;
    }
    return {};
}

}  // namespace

std::wstring AppDataDir() {
    const std::wstring base = LocalAppData();
    if (base.empty()) return {};
    return base + L"\\XianerShell";
}

bool EnsureAppDataDir() {
    const std::wstring dir = AppDataDir();
    if (dir.empty()) return false;
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

}  // namespace xs::paths
