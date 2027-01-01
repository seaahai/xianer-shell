#include "services/settings.h"

#include <windows.h>

#include <algorithm>
#include <utility>

#include "core/json.h"
#include "core/utf.h"
#include "platform/log.h"
#include "platform/paths.h"

namespace xs {
namespace {

constexpr int kSchemaVersion = 1;
constexpr wchar_t kFileName[] = L"settings.json";
constexpr size_t kMaxSettingsBytes = 256 * 1024;
constexpr size_t kMaxDockItems = kDockItemsMax;
constexpr size_t kMaxStringChars = 4096;

bool IsKnownWallpaperSource(const std::wstring& s) {
    return s == L"none" || s == L"local" || s == L"online";
}

bool IsKnownWallpaperFit(const std::wstring& s) {
    return s == L"fill" || s == L"fit" || s == L"stretch" || s == L"center" || s == L"tile";
}

std::wstring Bounded(std::wstring w) {
    if (w.size() > kMaxStringChars) w.resize(kMaxStringChars);
    return w;
}

bool ReadAllBytes(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) != FALSE && size.QuadPart >= 0 &&
              size.QuadPart <= static_cast<LONGLONG>(kMaxSettingsBytes);
    if (ok) {
        out.resize(static_cast<size_t>(size.QuadPart));
        size_t total = 0;
        while (total < out.size()) {
            DWORD got = 0;
            const DWORD want = static_cast<DWORD>(out.size() - total);
            if (!ReadFile(h, out.data() + total, want, &got, nullptr)) {
                ok = false;
                break;
            }
            if (got == 0) break;
            total += got;
        }
        out.resize(total);
    }
    CloseHandle(h);
    return ok;
}

}  // namespace

// 从 "C:\Windows\System32\notepad.exe" 推出 "notepad"；shell:/ms- 目标原样返回
std::wstring DockDisplayNameFromTarget(const std::wstring& target) {
    if (target.rfind(L"shell:", 0) == 0 || target.rfind(L"ms-", 0) == 0) return Bounded(target);
    size_t end = target.size();
    while (end > 0 && (target[end - 1] == L'\\' || target[end - 1] == L'/')) --end;
    const size_t sep = target.find_last_of(L"\\/", end > 0 ? end - 1 : 0);
    const size_t begin = sep == std::wstring::npos ? 0 : sep + 1;
    std::wstring base = target.substr(begin, end - begin);
    // 只去掉像扩展名的短后缀，避免把 "Microsoft.WindowsCalculator_...!App" 截成 "Microsoft"
    const size_t dot = base.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0 && base.size() - dot <= 10) base.resize(dot);
    if (base.empty()) base = target;
    return Bounded(std::move(base));
}

int AppendPinnedPaths(std::vector<DockItem>& items, const std::vector<std::wstring>& paths,
                      std::wstring* lastName, bool* hitLimit) {
    if (lastName) lastName->clear();
    if (hitLimit) *hitLimit = false;
    int added = 0;
    for (const auto& raw : paths) {
        if (raw.empty()) continue;
        // 只接受真实存在的文件（exe / 快捷方式 / 脚本等），目录与不存在的路径忽略
        const DWORD attr = GetFileAttributesW(raw.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        const bool dup = std::any_of(items.begin(), items.end(),
                                     [&raw](const DockItem& it) { return _wcsicmp(it.target.c_str(), raw.c_str()) == 0; });
        if (dup) continue;
        if (items.size() >= kDockItemsMax) {
            if (hitLimit) *hitLimit = true;
            break;
        }
        DockItem item;
        item.target = raw;
        item.name = DockDisplayNameFromTarget(raw);
        if (item.name.empty()) item.name = raw;
        items.push_back(std::move(item));
        if (lastName) *lastName = items.back().name;
        ++added;
    }
    return added;
}

std::vector<DockItem> DefaultDockItems() {
    return {
        {L"文件资源管理器", L"C:\\Windows\\explorer.exe"},
        {L"记事本", L"C:\\Windows\\System32\\notepad.exe"},
        {L"计算器", L"C:\\Windows\\System32\\calc.exe"},
        {L"命令提示符", L"C:\\Windows\\System32\\cmd.exe"},
        {L"设置", L"C:\\Windows\\ImmersiveControlPanel\\SystemSettings.exe"},
    };
}

SettingsStore::SettingsStore(std::wstring path) : path_(std::move(path)) {}

std::wstring SettingsStore::DefaultPath() {
    const std::wstring dir = paths::AppDataDir();
    if (dir.empty()) return {};
    return dir + L"\\" + kFileName;
}

float SurfaceOpacityFactor(int percent) {
    return static_cast<float>(std::clamp(percent, 0, 100)) / 100.0f;
}

// 旧版设置的档位字符串换算：opaque = 100 / semi = 50 / clear = 0
static int SurfaceOpacityPercentFromName(const std::wstring& name) {
    if (name == L"clear") return 0;
    if (name == L"semi") return 50;
    return 100;
}

std::string SettingsStore::ToJson(const Settings& s) {
    JsonValue root = JsonValue::MakeObject();
    root["version"] = JsonValue(static_cast<double>(kSchemaVersion));

    JsonValue dock = JsonValue::MakeObject();
    dock["visible"] = JsonValue(s.dockVisible);
    dock["tray"] = JsonValue(s.dockTray);
    dock["hide_taskbar"] = JsonValue(s.dockHideTaskbar);
    dock["floating"] = JsonValue(s.dockFloating);
    dock["monitor"] = JsonValue(Utf8FromWide(s.dockMonitor));
    dock["opacity"] = JsonValue(static_cast<double>(s.dockSurface.opacity));
    dock["offset_x"] = JsonValue(static_cast<double>(s.dockSurface.offsetX));
    dock["offset_y"] = JsonValue(static_cast<double>(s.dockSurface.offsetY));
    JsonValue items = JsonValue::MakeArray();
    for (const auto& it : s.dockItems) {
        JsonValue entry = JsonValue::MakeObject();
        entry["name"] = JsonValue(Utf8FromWide(it.name));
        entry["target"] = JsonValue(Utf8FromWide(it.target));
        items.items().push_back(std::move(entry));
    }
    dock["items"] = std::move(items);
    root["dock"] = std::move(dock);

    JsonValue wallpaper = JsonValue::MakeObject();
    wallpaper["source"] = JsonValue(Utf8FromWide(s.wallpaper.source));
    wallpaper["path"] = JsonValue(Utf8FromWide(s.wallpaper.path));
    wallpaper["fit"] = JsonValue(Utf8FromWide(s.wallpaper.fit));
    JsonValue local = JsonValue::MakeArray();
    for (const auto& p : s.wallpaper.localList) {
        local.items().push_back(JsonValue(Utf8FromWide(p)));
    }
    wallpaper["local"] = std::move(local);
    wallpaper["rotate"] = JsonValue(s.wallpaper.rotate);
    wallpaper["rotate_minutes"] = JsonValue(static_cast<double>(s.wallpaper.rotateMinutes));
    root["wallpaper"] = std::move(wallpaper);

    JsonValue island = JsonValue::MakeObject();
    island["visible"] = JsonValue(s.islandVisible);
    island["monitor"] = JsonValue(Utf8FromWide(s.islandMonitor));
    island["opacity"] = JsonValue(static_cast<double>(s.islandSurface.opacity));
    island["offset_x"] = JsonValue(static_cast<double>(s.islandSurface.offsetX));
    island["offset_y"] = JsonValue(static_cast<double>(s.islandSurface.offsetY));
    root["island"] = std::move(island);

    JsonValue widgets = JsonValue::MakeObject();
    widgets["spectrum"] = JsonValue(s.spectrumWidget);
    widgets["spectrum_opacity"] = JsonValue(static_cast<double>(s.spectrum.opacity));
    widgets["spectrum_offset_x"] = JsonValue(static_cast<double>(s.spectrum.offsetX));
    widgets["spectrum_offset_y"] = JsonValue(static_cast<double>(s.spectrum.offsetY));
    widgets["spectrum_scale"] = JsonValue(static_cast<double>(s.spectrum.scale));
    root["widgets"] = std::move(widgets);

    JsonValue taskbar = JsonValue::MakeObject();
    taskbar["hide_mode"] = JsonValue(Utf8FromWide(s.taskbarHideMode == L"auto" ? L"auto" : L"full"));
    root["taskbar"] = std::move(taskbar);
    root["desktop_icons"] = JsonValue(Utf8FromWide(
        s.desktopIcons == L"doubleclick" ? L"doubleclick" : (s.desktopIcons == L"hidden" ? L"hidden" : L"show")));

    JsonValue account = JsonValue::MakeObject();
    account["linked"] = JsonValue(s.account.linked);
    account["name"] = JsonValue(Utf8FromWide(s.account.name));
    account["vip_level"] = JsonValue(static_cast<double>(s.account.vipLevel));
    account["vip_expire"] = JsonValue(static_cast<double>(s.account.vipExpire));
    account["vip_checked_at"] = JsonValue(static_cast<double>(s.account.vipCheckedAt));
    root["account"] = std::move(account);

    return root.Dump(2);
}

bool SettingsStore::FromJson(std::string_view text, Settings& out, std::string* error) {
    JsonValue root;
    if (!JsonValue::Parse(text, root, error)) return false;
    if (!root.is_object()) {
        if (error) *error = "root is not an object";
        return false;
    }

    // 任何字段缺失、类型不符或取值未知时保留默认值，不让一份坏数据拖垮整个外壳
    Settings s;

    // Dock / 灵动岛共用的外观字段：opacity + offset_x/offset_y（超出范围的值直接丢弃）
    auto readSurface = [](const JsonValue& obj, SurfaceSettings& out) {
        if (const JsonValue* v = obj.Find("opacity")) {
            if (v->is_number()) {
                const double d = v->as_number();
                if (d >= 0.0 && d <= 100.0) out.opacity = static_cast<int>(d + 0.5);
            } else if (v->is_string()) {
                const std::wstring w = WideFromUtf8(v->as_string());
                if (w == L"opaque" || w == L"semi" || w == L"clear") out.opacity = SurfaceOpacityPercentFromName(w);
            }
        }
        if (const JsonValue* v = obj.Find("offset_x"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= -4000.0 && d <= 4000.0) out.offsetX = static_cast<int>(d);
        }
        if (const JsonValue* v = obj.Find("offset_y"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= -4000.0 && d <= 4000.0) out.offsetY = static_cast<int>(d);
        }
    };

    if (const JsonValue* dock = root.Find("dock"); dock && dock->is_object()) {
        if (const JsonValue* vis = dock->Find("visible"); vis && vis->is_bool()) {
            s.dockVisible = vis->as_bool();
        }
        if (const JsonValue* tray = dock->Find("tray"); tray && tray->is_bool()) {
            s.dockTray = tray->as_bool();
        }
        if (const JsonValue* hide = dock->Find("hide_taskbar"); hide && hide->is_bool()) {
            s.dockHideTaskbar = hide->as_bool();
        }
        if (const JsonValue* flt = dock->Find("floating"); flt && flt->is_bool()) {
            s.dockFloating = flt->as_bool();
        }
        if (const JsonValue* mon = dock->Find("monitor"); mon && mon->is_string()) {
            std::wstring w = WideFromUtf8(mon->as_string());
            if (w.size() > 128) w.resize(128);
            s.dockMonitor = std::move(w);
        }
        readSurface(*dock, s.dockSurface);
        if (const JsonValue* items = dock->Find("items"); items && items->is_array()) {
            for (const JsonValue& entry : items->items()) {
                if (s.dockItems.size() >= kMaxDockItems) break;
                if (!entry.is_object()) continue;
                const JsonValue* target = entry.Find("target");
                if (!target || !target->is_string()) continue;
                DockItem item;
                item.target = Bounded(WideFromUtf8(target->as_string()));
                if (item.target.empty()) continue;
                if (const JsonValue* name = entry.Find("name"); name && name->is_string()) {
                    item.name = Bounded(WideFromUtf8(name->as_string()));
                }
                if (item.name.empty()) item.name = DockDisplayNameFromTarget(item.target);
                s.dockItems.push_back(std::move(item));
            }
        }
    }

    if (const JsonValue* wp = root.Find("wallpaper"); wp && wp->is_object()) {
        if (const JsonValue* v = wp->Find("source"); v && v->is_string()) {
            std::wstring w = Bounded(WideFromUtf8(v->as_string()));
            if (IsKnownWallpaperSource(w)) s.wallpaper.source = std::move(w);
        }
        if (const JsonValue* v = wp->Find("path"); v && v->is_string()) {
            s.wallpaper.path = Bounded(WideFromUtf8(v->as_string()));
        }
        if (const JsonValue* v = wp->Find("fit"); v && v->is_string()) {
            std::wstring w = Bounded(WideFromUtf8(v->as_string()));
            if (IsKnownWallpaperFit(w)) s.wallpaper.fit = std::move(w);
        }
        if (const JsonValue* v = wp->Find("local"); v && v->is_array()) {
            for (const JsonValue& entry : v->items()) {
                if (s.wallpaper.localList.size() >= kLocalWallpaperMax) break;
                if (!entry.is_string()) continue;
                std::wstring p = Bounded(WideFromUtf8(entry.as_string()));
                if (p.empty()) continue;
                s.wallpaper.localList.push_back(std::move(p));
            }
        }
        if (const JsonValue* v = wp->Find("rotate"); v && v->is_bool()) {
            s.wallpaper.rotate = v->as_bool();
        }
        if (const JsonValue* v = wp->Find("rotate_minutes"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= static_cast<double>(kWallpaperRotateMinMinutes) &&
                d <= static_cast<double>(kWallpaperRotateMaxMinutes)) {
                s.wallpaper.rotateMinutes = static_cast<int>(d);
            }
        }
    }

    if (const JsonValue* island = root.Find("island"); island && island->is_object()) {
        if (const JsonValue* v = island->Find("visible"); v && v->is_bool()) s.islandVisible = v->as_bool();
        if (const JsonValue* v = island->Find("monitor"); v && v->is_string()) {
            std::wstring w = WideFromUtf8(v->as_string());
            if (w.size() > 128) w.resize(128);
            s.islandMonitor = std::move(w);
        }
        readSurface(*island, s.islandSurface);
    }

    if (const JsonValue* widgets = root.Find("widgets"); widgets && widgets->is_object()) {
        if (const JsonValue* v = widgets->Find("spectrum"); v && v->is_bool()) s.spectrumWidget = v->as_bool();
        if (const JsonValue* v = widgets->Find("spectrum_opacity"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= 0.0 && d <= 100.0) s.spectrum.opacity = static_cast<int>(d + 0.5);
        }
        if (const JsonValue* v = widgets->Find("spectrum_offset_x"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= -4000.0 && d <= 4000.0) s.spectrum.offsetX = static_cast<int>(d);
        }
        if (const JsonValue* v = widgets->Find("spectrum_offset_y"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= -4000.0 && d <= 4000.0) s.spectrum.offsetY = static_cast<int>(d);
        }
        if (const JsonValue* v = widgets->Find("spectrum_scale"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= static_cast<double>(kSpectrumScaleMin) && d <= static_cast<double>(kSpectrumScaleMax)) {
                s.spectrum.scale = static_cast<int>(d + 0.5);
            }
        }
    }

    if (const JsonValue* taskbar = root.Find("taskbar"); taskbar && taskbar->is_object()) {
        // 旧版本写入的 transparent 字段已废弃（Win11 任务栏透明化已移除），读取时忽略
        if (const JsonValue* v = taskbar->Find("hide_mode"); v && v->is_string()) {
            const std::wstring w = WideFromUtf8(v->as_string());
            if (w == L"auto" || w == L"full") s.taskbarHideMode = w;
        }
    }
    if (const JsonValue* v = root.Find("desktop_icons"); v && v->is_string()) {
        const std::wstring w = WideFromUtf8(v->as_string());
        if (w == L"show" || w == L"doubleclick" || w == L"hidden") s.desktopIcons = w;
    }

    if (const JsonValue* acct = root.Find("account"); acct && acct->is_object()) {
        if (const JsonValue* v = acct->Find("linked"); v && v->is_bool()) s.account.linked = v->as_bool();
        if (const JsonValue* v = acct->Find("name"); v && v->is_string()) {
            std::wstring w = Bounded(WideFromUtf8(v->as_string()));
            if (w.size() > 128) w.resize(128);
            s.account.name = std::move(w);
        }
        if (const JsonValue* v = acct->Find("vip_level"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= 0.0 && d <= 9.0) s.account.vipLevel = static_cast<int>(d);
        }
        if (const JsonValue* v = acct->Find("vip_expire"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= 0.0 && d <= 4102444800.0) s.account.vipExpire = static_cast<long long>(d);
        }
        if (const JsonValue* v = acct->Find("vip_checked_at"); v && v->is_number()) {
            const double d = v->as_number();
            if (d >= 0.0 && d <= 4102444800.0) s.account.vipCheckedAt = static_cast<long long>(d);
        }
    }

    out = std::move(s);
    return true;
}

SettingsStore::LoadResult SettingsStore::Load(Settings& out) const {
    out = Settings{};
    if (path_.empty()) return LoadResult::Failed;

    HANDLE probe = CreateFileW(path_.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (probe == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return LoadResult::DefaultsMissing;
        log::Line(L"Settings: open '%ls' failed: %lu", path_.c_str(), err);
        return LoadResult::Failed;
    }
    CloseHandle(probe);

    std::string bytes;
    std::string error;
    Settings loaded;
    if (ReadAllBytes(path_, bytes) && FromJson(bytes, loaded, &error)) {
        out = std::move(loaded);
        return LoadResult::Loaded;
    }

    // 损坏或超限：先备份原文件再回退默认值，避免用户手写的文件被下一次保存直接覆盖掉
    const std::wstring backup = path_ + L".bak";
    const BOOL moved = MoveFileExW(path_.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING);
    log::Line(L"Settings: '%ls' unusable (%hs); %s '%ls'", path_.c_str(),
              error.empty() ? "read failed or too large" : error.c_str(),
              moved ? L"backed up to" : L"backup failed for", backup.c_str());
    out = Settings{};
    return moved ? LoadResult::CorruptBackedUp : LoadResult::Failed;
}

bool SettingsStore::Save(const Settings& settings) const {
    if (path_.empty() || !paths::EnsureAppDataDir()) {
        log::Line(L"Settings: app data directory unavailable");
        return false;
    }

    const std::string body = ToJson(settings);
    const std::wstring tmp = path_ + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";

    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        log::Line(L"Settings: create '%ls' failed: %lu", tmp.c_str(), GetLastError());
        return false;
    }

    DWORD written = 0;
    BOOL ok = WriteFile(h, body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
    if (!ok || written != static_cast<DWORD>(body.size())) ok = FALSE;
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    const DWORD writeErr = ok ? 0 : GetLastError();
    CloseHandle(h);

    if (!ok) {
        log::Line(L"Settings: write '%ls' failed: %lu", tmp.c_str(), writeErr);
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        log::Line(L"Settings: replace '%ls' failed: %lu", path_.c_str(), GetLastError());
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

}  // namespace xs
