#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace xs {

// 启动台里的一个应用（来自桌面快捷方式）。
struct AppEntry {
    std::wstring name;  // 显示名（快捷方式文件名去掉 .lnk）
    std::wstring path;  // .lnk 全路径，交给 ShellExecuteW 打开
};

// "Google Chrome.lnk" → "Google Chrome"：去扩展名、合并多余空白、去首尾空白。
std::wstring CleanShortcutName(std::wstring_view filename);
// 卸载、帮助、说明、网站、更新之类的快捷方式不进启动台。
bool IsUnwantedShortcut(const std::wstring& name);
// 递归扫描若干目录下的 .lnk（深度 ≤ 4，跳过 Startup/启动 目录），同名去重（保留先遇到的），
// 按名称不区分大小写排序，最多 limit 条。
std::vector<AppEntry> ScanShortcutDirs(const std::vector<std::wstring>& dirs, std::size_t limit = 240);
// 开始菜单应用列表；环境变量 XIANER_START_MENU_DIR（分号分隔）可覆盖扫描目录（自动化测试用）。
std::vector<AppEntry> ScanStartMenuApps(std::size_t limit = 240);

// 桌面快捷方式列表（只扫桌面顶层目录的 .lnk/.url，不递归子目录）；启动台只显示桌面图标。
std::vector<AppEntry> ScanDesktopApps(std::size_t limit = 240);

}  // namespace xs
