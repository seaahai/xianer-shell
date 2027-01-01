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

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, 0, nullptr, &raw)) || !raw) return {};
    std::wstring out = raw;
    CoTaskMemFree(raw);
    return out;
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

std::vector<std::wstring> StartMenuProgramsDirs() {
    std::vector<std::wstring> dirs;
    for (const KNOWNFOLDERID* id : {&FOLDERID_Programs, &FOLDERID_CommonPrograms}) {
        const std::wstring dir = KnownFolder(*id);
        if (dir.empty()) continue;
        const DWORD attr = GetFileAttributesW(dir.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        dirs.push_back(dir);
    }
    return dirs;
}

std::vector<std::wstring> DesktopDirs() {
    std::vector<std::wstring> dirs;
    // 环境变量 XIANER_DESKTOP_DIR（分号分隔）可覆盖扫描目录（自动化测试用）
    wchar_t buf[4096]{};
    const DWORD n = GetEnvironmentVariableW(L"XIANER_DESKTOP_DIR", buf, 4096);
    if (n > 0 && n < 4096) {
        const std::wstring raw(buf, n);
        size_t start = 0;
        while (start <= raw.size()) {
            const size_t semi = raw.find(L';', start);
            const std::wstring part = raw.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
            if (!part.empty()) dirs.push_back(part);
            if (semi == std::wstring::npos) break;
            start = semi + 1;
        }
        return dirs;
    }
    for (const KNOWNFOLDERID* id : {&FOLDERID_Desktop, &FOLDERID_PublicDesktop}) {
        const std::wstring dir = KnownFolder(*id);
        if (dir.empty()) continue;
        const DWORD attr = GetFileAttributesW(dir.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        dirs.push_back(dir);
    }
    return dirs;
}

}  // namespace xs::paths
