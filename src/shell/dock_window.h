#pragma once

#include <windows.h>

#include <memory>

#include "core/renderer.h"

namespace xs {

// 屏幕底部的 Dock 占位窗口：纯 GPU 合成、无重定向位图、不可激活。
class DockWindow {
public:
    explicit DockWindow(HINSTANCE hinst);
    ~DockWindow();

    DockWindow(const DockWindow&) = delete;
    DockWindow& operator=(const DockWindow&) = delete;

    bool Create();
    void Show();
    void Hide();
    void Toggle();
    bool visible() const noexcept { return visible_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void Layout();
    UINT Dpi() const;

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::unique_ptr<Renderer> renderer_;
    bool visible_ = false;
};

}  // namespace xs
