#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>

namespace xs {

// 频谱固定参数（纯函数与 UI 共用）
inline constexpr int kSpectrumFftSize = 1024;
inline constexpr int kSpectrumBands = 20;
inline constexpr float kSpectrumMinHz = 50.0f;
inline constexpr float kSpectrumMaxHz = 12000.0f;

// 原地基 2 FFT（n 必须是 2 的幂）：实数放 re、虚数放 im。
void SpectrumFft(float* re, float* im, int n);

// 把一段单声道样本（长度 n，2 的幂）转换成 kSpectrumBands 个 0..1 的频带能量（对数频率、对数幅度）。
// 纯函数，无状态；用于单测与实际采集。
void SpectrumComputeBands(const float* samples, int n, float sampleRate, float* outBands, int bandCount);

// WASAPI loopback 频谱采集：专用线程事件驱动（系统无音频输出时事件不触发，不耗 CPU、不通知 UI），
// 采集默认渲染端点，1024 点 FFT → 20 个频带的平滑能量。设备失效时自动重开。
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

    // 取当前频带（拷贝 count 个值，不足 kSpectrumBands 的部分填 0）。
    void TakeBands(float* out, int count) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
