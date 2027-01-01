#pragma once

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "services/quick_controls.h"

namespace xs {

// 控制中心（托盘上拉框）里的一行：表情、输入法等真实托盘按钮（显示隐藏的图标/网络/音量已由内嵌控件替代）。
struct TrayPanelItem {
    std::wstring id;
    std::wstring name;
    std::wstring glyph;       // 单个 Segoe Fluent Icons 字形字符；空 = 应用图标
    std::wstring iconSource;  // 应用图标来源（exe 等）；空 = 用字形
};

// 隐藏托盘图标（来自镜像线程抓取的溢出浮层位图）。
struct TrayHiddenIcon {
    std::wstring name;
    int w = 0;
    int h = 0;
    std::vector<uint32_t> pixels;  // 0x00RRGGBB
};

// 托盘「上拉框」升级成类似 Windows 快速设置的控制中心：内嵌 Wi-Fi / 蓝牙开关、音量与亮度滑块、
// 「隐藏的图标」网格（直接列出并触发溢出浮层里的托盘图标），底部保留表情 / 输入法等托盘按钮行。
// 普通 GDI 弹出窗口（DWM 圆角）；打开时自己激活（与系统托盘浮层一致），失去激活即自动收起
// （点击面板外任何位置 / 切换前台 / Esc 都可靠生效），关闭后把焦点还给原前台窗口。
class TrayPanelWindow {
public:
    explicit TrayPanelWindow(HINSTANCE hinst);
    ~TrayPanelWindow();

    TrayPanelWindow(const TrayPanelWindow&) = delete;
    TrayPanelWindow& operator=(const TrayPanelWindow&) = delete;

    void SetItems(std::vector<TrayPanelItem> items);
    void SetQuickState(const QuickState& state);
    void SetHiddenIcons(std::vector<TrayHiddenIcon> icons);
    void ShowAnchored(const RECT& anchor);
    void Toggle(const RECT& anchor);
    void Hide();
    bool visible() const noexcept { return visible_; }

    // 托盘按钮行：左键执行真实按钮；右键弹真实菜单
    void SetActivateHandler(std::function<void(const std::wstring&)> handler) { activate_ = std::move(handler); }
    void SetContextMenuHandler(std::function<void(const std::wstring&)> handler) { contextMenu_ = std::move(handler); }
    void SetHiddenHandler(std::function<void()> handler) { hidden_ = std::move(handler); }
    // 隐藏托盘图标：点击第 index 个（名字 name）
    void SetHiddenIconHandler(std::function<void(size_t, const std::wstring&)> handler) {
        hiddenIconActivate_ = std::move(handler);
    }
    // 隐藏托盘图标：右键第 index 个（弹出应用右键菜单，如退出）
    void SetHiddenIconContextHandler(std::function<void(size_t, const std::wstring&)> handler) {
        hiddenIconContext_ = std::move(handler);
    }
    // 开关控件：0 = Wi-Fi，1 = 蓝牙，2 = 静音；on 为目标状态
    void SetToggleHandler(std::function<void(int, bool)> handler) { toggle_ = std::move(handler); }
    // 滑杆控件：0 = 音量（0..100），1 = 亮度（0..100）
    void SetSliderHandler(std::function<void(int, int)> handler) { slider_ = std::move(handler); }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    struct Hit {
        enum Kind { None = 0, Wifi, Bt, Mute, Volume, Bright, Icon, Row };
        Kind kind = None;
        int index = 0;
    };

    bool EnsureWindow();
    bool EnsureFonts(float scale);
    void ApplyLayout();
    void RebuildHiddenBitmaps();
    void Paint(HDC hdc, const RECT& rc);
    void DrawToggleTile(HDC dc, const RECT& rc, const wchar_t* glyph, const std::wstring& title,
                        const std::wstring& detail, bool on, bool enabled, bool hot) const;
    void DrawSliderRow(HDC dc, const RECT& rc, const wchar_t* glyph, int percent, bool hotKnob, bool hotIcon,
                       bool mutedLook) const;
    int HitRow(int x, int y) const;
    Hit HitTest(int x, int y) const;
    void UpdateHover(int x, int y);
    void PollState();
    HICON IconFor(const std::wstring& source);
    int Px(float logical) const { return static_cast<int>(lround(logical * scale_)); }

    HINSTANCE hinst_ = nullptr;
    HWND hwnd_ = nullptr;
    std::vector<TrayPanelItem> items_;
    std::vector<RECT> rowRects_;  // 每行矩形（客户区像素）
    QuickState quick_;
    std::vector<TrayHiddenIcon> hiddenIcons_;
    std::vector<HBITMAP> hiddenBmps_;
    RECT anchor_{};
    RECT panel_{};  // 面板屏幕矩形
    float scale_ = 1.0f;
    int hoveredKind_ = 0;  // Hit::Kind
    int hoveredIndex_ = -1;
    int drag_ = 0;        // 0 = 无，1 = 音量，2 = 亮度
    int lastSliderValue_ = -1;  // 拖拽中上次发送的百分比（避免每像素重发）
    bool visible_ = false;
    bool tracking_ = false;
    bool escWasDown_ = false;
    bool activated_ = false;   // 打开时是否成功抢到前台（抢不到则退回轮询前台变化判断）
    HWND openedFg_ = nullptr;  // 打开前的原前台窗口（关闭时把焦点还回去）

    // 布局（客户区像素）
    RECT wifiRect_{};
    RECT btRect_{};
    RECT audioRow_{};
    RECT muteRect_{};
    RECT audioTrack_{};
    bool showAudio_ = false;
    RECT brightRow_{};
    RECT brightTrack_{};
    bool showBright_ = false;
    std::vector<RECT> iconRects_;
    bool showHidden_ = false;
    int dividerY_ = -1;  // 托盘按钮一排与隐藏图标网格之间的分隔线 y（客户区像素，-1 = 不画）

    HFONT fontRow_ = nullptr;
    HFONT fontSmall_ = nullptr;
    HFONT fontTitle_ = nullptr;
    HFONT fontGlyph_ = nullptr;
    HFONT fontCell_ = nullptr;
    float fontScale_ = 0.0f;
    std::unordered_map<std::wstring, HICON> icons_;
    std::function<void(const std::wstring&)> activate_;
    std::function<void(const std::wstring&)> contextMenu_;
    std::function<void()> hidden_;
    std::function<void(size_t, const std::wstring&)> hiddenIconActivate_;
    std::function<void(size_t, const std::wstring&)> hiddenIconContext_;
    std::function<void(int, bool)> toggle_;
    std::function<void(int, int)> slider_;
};

}  // namespace xs
