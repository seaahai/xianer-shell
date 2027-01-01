#include "services/app_index.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>
#include <functional>

#include "platform/paths.h"

namespace xs {
namespace {

std::wstring LowerAscii(std::wstring_view s) {
    std::wstring out(s);
    for (auto& c : out) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return out;
}

bool NeedsFiltering(const std::wstring& lowerName) {
    static const wchar_t* const kKeywords[] = {
        L"卸载", L"uninstall", L"帮助", L"help", L"readme", L"说明", L"网站", L"网址", L"官网",
        L"更新", L"update", L"许可证", L"license", L"文档", L"documentation", L"manual", L"用户指南",
        L"反馈", L"feedback", L"修复", L"repair", L"发行说明", L"release notes",
    };
    for (const wchar_t* kw : kKeywords) {
        if (lowerName.find(kw) != std::wstring::npos) return true;
    }
    return false;
}

}  // namespace

std::wstring CleanShortcutName(std::wstring_view filename) {
    std::wstring name(filename);
    if (name.size() >= 4) {
        const std::wstring tail = LowerAscii(std::wstring_view(name).substr(name.size() - 4));
        if (tail == L".lnk" || tail == L".url") name.resize(name.size() - 4);
    }
    std::wstring out;
    out.reserve(name.size());
    bool pendingSpace = false;
    for (wchar_t ch : name) {
        if (ch == L' ' || ch == L'\t' || ch == L'\u3000') {
            pendingSpace = !out.empty();
            continue;
        }
        if (pendingSpace) {
            out.push_back(L' ');
            pendingSpace = false;
        }
        out.push_back(ch);
    }
    return out;
}

bool IsUnwantedShortcut(const std::wstring& name) {
    return NeedsFiltering(LowerAscii(name));
}

std::vector<AppEntry> ScanShortcutDirs(const std::vector<std::wstring>& dirs, std::size_t limit) {
    std::vector<AppEntry> out;
    std::vector<std::wstring> seen;
    if (limit == 0) return out;

    std::function<void(const std::wstring&, int)> walk = [&](const std::wstring& dir, int depth) {
        if (depth > 4 || out.size() >= limit) return;
        WIN32_FIND_DATAW fd{};
        const std::wstring pattern = dir + L"\\*";
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;

        std::vector<std::wstring> subdirs;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                const std::wstring name = fd.cFileName;
                if (name == L"." || name == L"..") continue;
                const std::wstring lower = LowerAscii(name);
                if (lower == L"startup" || name == L"启动") continue;  // 开机启动项不算应用
                subdirs.push_back(dir + L"\\" + name);
            } else {
                const std::wstring file = fd.cFileName;
                const std::wstring lower = LowerAscii(file);
                if (lower.size() < 5 || lower.compare(lower.size() - 4, 4, L".lnk") != 0) continue;
                std::wstring name = CleanShortcutName(file);
                if (name.empty() || IsUnwantedShortcut(name)) continue;
                const std::wstring key = LowerAscii(name);
                if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
                seen.push_back(key);
                out.push_back(AppEntry{std::move(name), dir + L"\\" + file});
            }
        } while (FindNextFileW(h, &fd) && out.size() < limit);
        FindClose(h);

        std::sort(subdirs.begin(), subdirs.end());
        for (const auto& sub : subdirs) {
            if (out.size() >= limit) break;
            walk(sub, depth + 1);
        }
    };

    for (const auto& dir : dirs) {
        if (!dir.empty()) walk(dir, 0);
    }
    std::sort(out.begin(), out.end(), [](const AppEntry& a, const AppEntry& b) {
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    if (out.size() > limit) out.resize(limit);
    return out;
}

std::vector<AppEntry> ScanStartMenuApps(std::size_t limit) {
    std::vector<std::wstring> dirs;
    wchar_t buf[4096]{};
    const DWORD n = GetEnvironmentVariableW(L"XIANER_START_MENU_DIR", buf, 4096);
    if (n > 0 && n < 4096) {
        std::wstring raw(buf, n);
        size_t start = 0;
        while (start <= raw.size()) {
            const size_t semi = raw.find(L';', start);
            const std::wstring part = raw.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
            if (!part.empty()) dirs.push_back(part);
            if (semi == std::wstring::npos) break;
            start = semi + 1;
        }
    }
    if (dirs.empty()) dirs = paths::StartMenuProgramsDirs();
    return ScanShortcutDirs(dirs, limit);
}

std::vector<AppEntry> ScanDesktopApps(std::size_t limit) {
    std::vector<AppEntry> out;
    std::vector<std::wstring> seen;
    if (limit == 0) return out;
    for (const auto& dir : paths::DesktopDirs()) {
        WIN32_FIND_DATAW fd{};
        const std::wstring pattern = dir + L"\\*";
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            const std::wstring file = fd.cFileName;
            const std::wstring lower = LowerAscii(file);
            if (lower.size() < 5) continue;
            const std::wstring ext = lower.substr(lower.size() - 4);
            if (ext != L".lnk" && ext != L".url") continue;
            std::wstring name = CleanShortcutName(file);
            if (name.empty() || IsUnwantedShortcut(name)) continue;
            const std::wstring key = LowerAscii(name);
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
            seen.push_back(key);
            out.push_back(AppEntry{std::move(name), dir + L"\\" + file});
        } while (FindNextFileW(h, &fd) && out.size() < limit);
        FindClose(h);
    }
    std::sort(out.begin(), out.end(), [](const AppEntry& a, const AppEntry& b) {
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    if (out.size() > limit) out.resize(limit);
    return out;
}

}  // namespace xs
