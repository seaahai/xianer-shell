#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace xs {

// Dock 上的一个固定项。target 可以是 exe 绝对路径、.lnk 路径或 shell: 路径。
struct DockItem {
    std::wstring name;
    std::wstring target;
};

struct WallpaperSettings {
    std::wstring source = L"none";  // none | local | online
    std::wstring path;              // local：图片路径；online：已校验的本地缓存文件
    std::wstring fit = L"fill";     // fill | fit | stretch | center | tile
};

struct Settings {
    bool dockVisible = true;
    std::vector<DockItem> dockItems;  // 空 = 使用内置默认项（DefaultDockItems）
    WallpaperSettings wallpaper;
};

// 内置默认 Dock 项：只在 settings.json 的 dock.items 为空时使用。
std::vector<DockItem> DefaultDockItems();

// 从 target 推出显示名："C:\Windows\System32\notepad.exe" → "notepad"；shell:/ms- 目标原样返回。
std::wstring DockDisplayNameFromTarget(const std::wstring& target);

// 设置存储：%LOCALAPPDATA%\XianerShell\settings.json（UTF-8、无 BOM）。
// - Load 只读：文件缺失 → 默认值；内容损坏/超限 → 原文件改名为 settings.json.bak 后回退默认值
// - Save 原子写：同目录临时文件 → FlushFileBuffers → MoveFileEx 替换
// 约定只在 UI 线程调用；文件很小，但也不要放进高频路径（由 App 负责防抖落盘）。
class SettingsStore {
public:
    enum class LoadResult {
        Loaded,            // 读取并解析成功
        DefaultsMissing,   // 文件不存在，返回默认值（调用方应保存一次以生成文件）
        CorruptBackedUp,   // 文件损坏，已备份为 .bak 并返回默认值（调用方应保存一次）
        Failed,            // 读写失败，返回默认值
    };

    explicit SettingsStore(std::wstring path);

    // 默认路径；拿不到 %LOCALAPPDATA% 时返回空串。
    static std::wstring DefaultPath();

    const std::wstring& path() const noexcept { return path_; }

    LoadResult Load(Settings& out) const;
    bool Save(const Settings& settings) const;

    // 纯函数，便于单测：Settings <-> JSON 文本。
    static std::string ToJson(const Settings& settings);
    static bool FromJson(std::string_view text, Settings& out, std::string* error = nullptr);

private:
    std::wstring path_;
};

}  // namespace xs
