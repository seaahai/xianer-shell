#pragma once

#include <string>

namespace xs {

// 开机自启：HKCU\Software\Microsoft\Windows\CurrentVersion\Run 下的一个字符串值。
// 当前用户、无需管理员权限；卸载/关闭时删除该值，不留其它痕迹。
inline constexpr wchar_t kAutoStartValue[] = L"XianerShell";

// 注册表里写的命令行："<exe 路径>"（带引号，兼容路径中的空格）。
std::wstring AutoStartCommandLine(const std::wstring& exePath);

// 是否已启用：值存在，且（expectedExe 非空时）指向的正是给定的 exe（路径不区分大小写）。
bool IsAutoStartEnabled(const std::wstring& expectedExe = L"", const std::wstring& valueName = kAutoStartValue);

// 写入/删除自启值；enabled = true 时写 AutoStartCommandLine(exePath)。
bool SetAutoStartEnabled(bool enabled, const std::wstring& exePath,
                         const std::wstring& valueName = kAutoStartValue);

// 当前进程的可执行文件完整路径。
std::wstring CurrentExePath();

// 命令行是否等价于给定 exe（去掉首尾空白与引号，忽略大小写）；单测覆盖。
bool AutoStartMatchesExe(const std::wstring& command, const std::wstring& exePath);

}  // namespace xs
