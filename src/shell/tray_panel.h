#pragma once

#include <windows.h>

#include <cmath>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace xs {

// 托盘上拉框里的一行（由 App 从镜像快照的托盘项转换而来）。
struct TrayPanelItem {
    std::wstring id;
    std::wstring name;
    std::wstring glyph;       // 单个 Segoe Fluent Icons 字形字符；空 = 应用图标
    std::wstring iconSource;  // 应用图标来源（exe 等）；空 = 用字形
};

// 托盘「上拉框」：点击 Dock 右侧托盘按钮后在图标上方弹出的面板，把系统托盘里的功能
// （表情、输入法、网络、音量…）收进一个可点击列表；点击行执行对应托盘按钮，右键弹系统菜单。
// 普通 GDI 弹出窗口（DWM 圆角）；打开时自己激活（与系统托盘浮层一致），失去激活即自动收起
// （点击面板外任何位置 / 切换前台 / Esc 都可靠生效），关闭后把焦点还给原前台窗口。
class TrayPanelWindow {
public:
    explicit TrayPanelWindow(HINSTANCE hinst);
    ~TrayPanelWindow();

    TrayPanelWindow(const TrayPanelWindow&) = delete;
    TrayPanelWindow& operator=(const TrayPanelWindow&) = delete;

    void SetItems(std::vector<TrayPanelItem> items);
    void ShowAnchored(const RECT& anchor);
    void Toggle(const RECT& anchor);
    void Hide();
    bool visible() const noexcept { return visible_; }

    void SetActivateHandler(std::function<void(const std::wstring&)> handler) { activate_ = std::move(handler); }
    void SetContextMenuHandler(std::function<void(const std::wstring&)> handler) { contextMenu_ = std::move(handler); }
    void SetHiddenHandler(std::function<void()> handler) { hidden_ = std::move(handler); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    bool EnsureWindow();
    bool EnsureFonts(float scale);
    void ApplyLayout();
    void Paint(HDC hdc, const RECT& rc);
    int HitRow(int x, int y) const;
    void PollState();
    HICON IconFor(const std::wstring& source);
    int Px(float logical) const { return static_cast<int>(lround(logical * scale_)); }

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::vector<TrayPanelItem> items_;
    std::vector<RECT> rows_;  // 每行矩形（客户区像素）
    RECT anchor_{};
    RECT panel_{};  // 面板屏幕矩形
    float scale_ = 1.0f;
    int hovered_ = -1;
    bool visible_ = false;
    bool tracking_ = false;
    bool escWasDown_ = false;
    bool activated_ = false;   // 打开时是否成功抢到前台（抢不到则退回轮询前台变化判断）
    HWND openedFg_ = nullptr;  // 打开前的原前台窗口（关闭时把焦点还回去）
    HFONT fontRow_ = nullptr;
    HFONT fontGlyph_ = nullptr;
    float fontScale_ = 0.0f;
    std::unordered_map<std::wstring, HICON> icons_;
    std::function<void(const std::wstring&)> activate_;
    std::function<void(const std::wstring&)> contextMenu_;
    std::function<void()> hidden_;
};

}  // namespace xs
