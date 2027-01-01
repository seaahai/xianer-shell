#pragma once

#include <string>
#include <vector>

namespace xs::paths {

// 用户级数据目录：%LOCALAPPDATA%\XianerShell（日志、设置、缓存都放在这里）。
std::wstring AppDataDir();

// 确保 AppDataDir 存在；返回是否可用。
bool EnsureAppDataDir();

// 两个开始菜单程序目录（用户 + 所有用户）；跳过不存在的目录。用于启动台扫描快捷方式。
std::vector<std::wstring> StartMenuProgramsDirs();

// 桌面目录（用户桌面 + 公共桌面）；跳过不存在的目录。启动台只显示桌面图标（顶层 .lnk/.url）。
std::vector<std::wstring> DesktopDirs();

}  // namespace xs::paths
