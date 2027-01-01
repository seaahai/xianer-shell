#pragma once

#include <windows.h>

#include <optional>
#include <string>
#include <vector>

namespace xs {

// 系统打开文件对话框（需要调用线程已初始化 COM STA；由 App 在 UI 线程初始化）。
// 用户取消或失败返回 nullopt。
std::optional<std::wstring> PickImageFile(HWND owner);
// 多选图片（导入本地壁纸库）：用户取消或失败返回空列表。
std::vector<std::wstring> PickImageFiles(HWND owner);
std::optional<std::wstring> PickAppFile(HWND owner);

}  // namespace xs
