#pragma once

#include <windows.h>

#include <dwmapi.h>

#include <cmath>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace xs {

// Dock 悬停预览面板：悬停图标延迟后弹出，列出该应用的所有顶层窗口（多窗口 = 多张卡片），
// 每张卡片用 DwmRegisterThumbnail 实时显示窗口内容（最小化窗口同样能显示最后一帧）；
// 点击卡片切换到该窗口。必须是普通弹出窗口（不能是 layered / NOREDIRECTIONBITMAP），
// 否则 DWM 缩略图无法绘制到窗口上。
class DockPreviewWindow {
public:
    explicit DockPreviewWindow(HINSTANCE hinst);
    ~DockPreviewWindow();

    DockPreviewWindow(const DockPreviewWindow&) = delete;
    DockPreviewWindow& operator=(const DockPreviewWindow&) = delete;

    // 在 anchor（Dock 图标在屏幕上的矩形）上方列出 wins 的预览卡片；wins 为空时不显示。
    void ShowFor(const std::wstring& appName, const std::vector<HWND>& wins, const RECT& anchor);
    void Hide();
    bool visible() const noexcept { return visible_; }

    // 点击某张预览卡片：回调目标窗口句柄（预览已先隐藏）。
    void SetActivateHandler(std::function<void(HWND)> handler) { activate_ = std::move(handler); }
    // 预览自行收起（鼠标移出图标与预览区域）时通知所属 Dock 复位悬停状态。
    void SetHiddenHandler(std::function<void()> handler) { hidden_ = std::move(handler); }

private:
    struct Card {
        HWND hwnd = nullptr;
        std::wstring title;
        HICON icon = nullptr;  // 窗口小图标（底部标题行用）
        RECT cell{};   // 卡片矩形（客户区像素）
        RECT thumb{};  // 缩略图目标矩形（客户区像素）
        HTHUMBNAIL thumbHandle = nullptr;
        bool thumbOk = false;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureWindow();
    bool EnsureFonts(float scale);
    void ClearCards();
    void Paint(HDC hdc, const RECT& rc);
    int HitCard(int x, int y) const;
    void PollCursor();
    int Px(float logical) const { return static_cast<int>(lround(logical * scale_)); }

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::wstring appName_;
    std::vector<Card> cards_;
    RECT anchor_{};
    RECT panel_{};  // 预览窗口屏幕矩形
    float scale_ = 1.0f;
    int hovered_ = -1;
    bool visible_ = false;
    bool tracking_ = false;
    HFONT fontTitle_ = nullptr;
    float fontScale_ = 0.0f;
    std::function<void(HWND)> activate_;
    std::function<void()> hidden_;
};

}  // namespace xs
