#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace xs {

// 解析 .lnk 快捷方式，返回其目标路径；非 .lnk 原样返回；解析失败返回空串。
std::wstring ResolveShortcutTarget(const std::wstring& path);

// 由 Dock 固定目标（exe / .lnk）推出用于匹配已运行窗口的 exe 路径；非 exe（如 shell: / ms- / 文档）返回空串。
std::wstring LaunchExePath(const std::wstring& target);

// 查找属于指定 exe 的顶层可见窗口：先比较完整 exe 路径，找不到再退回按 exe 文件名比较
// （如 Win11 的 notepad.exe 实际由商店包里的 Notepad.exe 承载）。多个候选时优先非最小化、
// Z 序靠前的窗口。找不到返回 nullptr。
HWND FindTopLevelWindowForExe(const std::wstring& exePath);

// 按窗口标题精确查找顶层可见窗口（不区分大小写）；找不到返回 nullptr。
HWND FindTopLevelWindowByTitle(const std::wstring& title);

// 列出某个 Dock 项对应的全部应用顶层窗口（按 Z 序、去重；悬停预览用，多窗口全部返回）：
// id 为镜像项 id（"hwnd:<hex>" 或 AUMID），iconSource 为图标解析名（shell:AppsFolder\<aumid> 或 exe 路径），
// name 为显示名兜底（按 exe 名 / 窗口标题匹配）。找不到返回空。
std::vector<HWND> FindPreviewWindows(const std::wstring& id, const std::wstring& iconSource,
                                     const std::wstring& name);

// 类似任务栏点击：最小化的窗口还原并置前；当前前台窗口最小化；其它窗口置前。
// 返回是否确认切换/最小化成功。
bool ActivateTopLevelWindow(HWND hwnd);

// 强制切换到窗口（最小化的还原并置前），不做「前台则最小化」的切换语义。
bool SwitchToTopLevelWindow(HWND hwnd);

// 模拟一次 Win 键（系统级开关开始菜单；不依赖任务栏窗口可见，任务栏隐藏时也可用）。
void SendStartMenuKey();

}  // namespace xs
