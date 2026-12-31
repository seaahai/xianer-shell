#pragma once

#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "core/renderer.h"
#include "core/surface.h"
#include "platform/shell_icon.h"
#include "services/settings.h"

namespace xs {

// 屏幕底部的 Dock：纯 GPU 合成、无重定向位图、不可激活。
// 背景与每个图标各占一块独立 Surface，只光栅化一次；悬停放大只改视觉的变换矩阵并 Commit，
// 不重绘、不重排版。图标由后台 STA 线程用 IShellItemImageFactory 提取后回投 UI 线程。
class DockWindow {
public:
    // items 为空时使用内置默认项（DefaultDockItems）；不存在目标文件的项会被跳过。
    DockWindow(HINSTANCE hinst, std::vector<DockItem> items);
    ~DockWindow();

    DockWindow(const DockWindow&) = delete;
    DockWindow& operator=(const DockWindow&) = delete;

    bool Create();
    void Show();
    void Hide();
    void Toggle();
    void SetItems(std::vector<DockItem> items);
    bool visible() const noexcept { return visible_; }

private:
    struct Item {
        std::wstring name;
        std::wstring path;
        Surface surface;
        ComPtr<ID2D1Bitmap> iconBitmap;
        bool iconLoaded = false;
        float scale = 1.0f;   // 当前缩放（1.0 = 静止尺寸）
        float target = 1.0f;  // 目标缩放
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void BuildItems();
    void Layout();
    bool RenderBackground();
    bool RenderItemTile(size_t index);
    void ApplyTransforms();

    void UpdateHover(int clientX, int clientY);
    void SetHover(int index);
    void StartAnimation();
    void StopAnimation();
    void StepAnimation();
    void LaunchItem(size_t index);

    void StartIconLoader();
    void StopIconLoader();
    void OnIconReady(size_t index);

    float DpiScale() const;
    float LogicalWidth() const;
    float LogicalHeight() const;

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::vector<DockItem> configuredItems_;
    std::unique_ptr<Renderer> renderer_;
    Surface background_;
    std::vector<Item> items_;
    bool visible_ = false;

    int hovered_ = -1;
    bool trackingMouse_ = false;
    UINT_PTR animTimer_ = 0;
    ULONGLONG lastTick_ = 0;

    std::thread iconThread_;
    std::atomic<bool> iconStop_{false};
    std::mutex iconMutex_;
    std::vector<IconPixels> pendingIcons_;
};

}  // namespace xs
