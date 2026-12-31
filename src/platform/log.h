#pragma once

namespace xs::log {

// 初始化日志目录（%LOCALAPPDATA%\XianerShell）。
void Init();

// 写入一行日志：OutputDebugString + 追加到 shell.log（UTF-8）。
void Line(const wchar_t* fmt, ...);

}  // namespace xs::log
