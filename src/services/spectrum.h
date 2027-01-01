#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace xs {

// 频谱固定参数（纯函数与 UI 共用；与旧版桌面频谱一致：86 根柱、4096 点 FFT、55Hz–13kHz 对数分频）
inline constexpr int kSpectrumFftSize = 4096;
inline constexpr int kSpectrumBands = 86;
inline constexpr float kSpectrumMinHz = 55.0f;
inline constexpr float kSpectrumMaxHz = 13000.0f;

// 原地基 2 FFT（n 必须是 2 的幂）：实数放 re、虚数放 im。
void SpectrumFft(float* re, float* im, int n);

// 第 band 个频段的中心频率（Hz）：从 kSpectrumMinHz 对数分频到 min(kSpectrumMaxHz, sampleRate*0.45)，
// 频段 0 是最低频（约 55Hz），最后一个频段是最高频（约 13kHz）。
float SpectrumBandCenterHz(int band, int bandCount, float sampleRate);

// 把一段单声道样本（n 为 2 的幂）去直流 + Hann 窗 + FFT，按对数分频得到 bandCount 个频段的 dBFS：
// 频段 0 = 最低频 → 最后一个 = 最高频；1kHz 以上每倍频程 +3dB（封顶 +12dB）粉噪倾斜补偿。
// 静音约 -140；非法输入把 outDb 全部填 -140。
void SpectrumComputeDb(const float* samples, int n, float sampleRate, float* outDb, int bandCount);

// WASAPI loopback 频谱采集：专用线程事件驱动（系统无音频输出时事件不触发，不耗 CPU），
// 采集默认渲染端点，4096 点 FFT → 86 个频段；内部做 Lume 风格动态：
// 相对局部包络的对比度映射（多数柱伏底、局部峰成山丘）、dB 快起慢落平滑、1-2-1 邻域平滑、
// 低频鼓点冲击、快起 + 二次重力下落。设备失效时自动重开。
// 约定：UI 线程只调用 Start/Stop/TakeBands，全部非阻塞。
class SpectrumCapture {
public:
    SpectrumCapture();
    ~SpectrumCapture();

    SpectrumCapture(const SpectrumCapture&) = delete;
    SpectrumCapture& operator=(const SpectrumCapture&) = delete;

    bool Start(HWND notifyWnd, UINT notifyMsg);
    void Stop();
    bool running() const noexcept;

    // 取当前频段（0..1，拷贝 count 个值，不足 kSpectrumBands 的部分填 0）。
    void TakeBands(float* out, int count) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
