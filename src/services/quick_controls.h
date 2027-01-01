#pragma once

#include <windows.h>

#include <memory>
#include <string>

namespace xs {

// 托盘上拉框（控制中心）里内嵌控件的状态快照：Wi-Fi / 蓝牙开关、音量、亮度。
// 全部由后台工作线程查询与设置（Core Audio / WLAN API / WinRT Radio / DDC-CI），UI 线程只读快照。
struct QuickState {
    bool wifiSupported = false;
    bool wifiOn = false;
    std::wstring wifiDetail;  // 当前 SSID / 未连接 / 已关闭 / 不可用

    bool btSupported = false;
    bool btOn = false;
    std::wstring btDetail;  // 已开启 / 已关闭 / 不可用

    bool audioOk = false;
    float volume = 0.0f;  // 0..1
    bool muted = false;

    bool brightnessOk = false;
    int brightness = 0;
    int brightnessMax = 100;
};

// 后台控件服务：一个工作线程顺序处理命令（避免阻塞 UI 线程），状态变化后 PostMessage(notifyMsg) 通知。
class QuickControls {
public:
    QuickControls();
    ~QuickControls();

    QuickControls(const QuickControls&) = delete;
    QuickControls& operator=(const QuickControls&) = delete;

    bool Start(HWND notifyWnd, UINT notifyMsg);
    void Stop();
    bool running() const noexcept;

    void RequestRefresh();
    void SetWifiEnabled(bool on);
    void SetBluetoothEnabled(bool on);
    void SetMuted(bool muted);
    void SetVolume(float volume);  // 0..1
    void SetBrightness(int value); // 0..max

    bool Snapshot(QuickState* out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
