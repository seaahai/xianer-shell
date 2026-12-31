#pragma once

#include <string>

namespace xs::paths {

// 用户级数据目录：%LOCALAPPDATA%\XianerShell（日志、设置、缓存都放在这里）。
std::wstring AppDataDir();

// 确保 AppDataDir 存在；返回是否可用。
bool EnsureAppDataDir();

}  // namespace xs::paths
