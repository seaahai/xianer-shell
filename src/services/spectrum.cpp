#include "services/spectrum.h"

#include <audioclient.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include "platform/log.h"

namespace xs {
namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr DWORD kIdleWaitMs = 120;         // 无音频事件时的等待粒度
constexpr ULONGLONG kSilenceMs = 300;      // 超过这么久没有超过 -62dBFS 的样本视为静音
constexpr ULONGLONG kFftIntervalMs = 16;   // FFT / 发布节奏：约 60fps，与显示同步

// 映射参数（与旧版桌面频谱 AudioSpectrum.cs 标定一致：扫频/音乐下多数柱伏底、局部峰成山丘）
constexpr float kContrastStartDb = 1.5f;   // 高于局部频谱包络多少 dB 开始冒头
constexpr float kContrastSpanDb = 10.5f;   // 再高这么多 dB 到满高
constexpr float kGamma = 1.35f;            // 对比曲线
constexpr float kBlurMix = 0.55f;          // 沿频段轴 1-2-1 平滑占比

// 时间域丝滑参数（16ms 帧）
constexpr float kDbRiseK = 0.56f;          // dB 快起平滑
constexpr float kDbFallK = 0.28f;          // dB 较快落平滑
constexpr float kRiseK = 0.70f;            // 柱高上升一阶趋近
constexpr float kFallStep = 0.040f;        // 每帧（16ms）下落步长
constexpr float kGravity = 4.6f;           // 二次重力系数
constexpr float kFloorTarget = 0.03f;      // 静音/平坦底噪时的最低柱高

}  // namespace

void SpectrumFft(float* re, float* im, int n) {
    if (!re || !im || n <= 1) return;
    for (int i = 1, j = 0; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        const float ang = -2.0f * kPi / static_cast<float>(len);
        const float wr = std::cos(ang);
        const float wi = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            float cr = 1.0f;
            float ci = 0.0f;
            const int half = len >> 1;
            for (int j = 0; j < half; ++j) {
                const float ur = re[i + j];
                const float ui = im[i + j];
                const float xr = re[i + j + half];
                const float xi = im[i + j + half];
                const float vr = xr * cr - xi * ci;
                const float vi = xr * ci + xi * cr;
                re[i + j] = ur + vr;
                im[i + j] = ui + vi;
                re[i + j + half] = ur - vr;
                im[i + j + half] = ui - vi;
                const float ncr = cr * wr - ci * wi;
                ci = cr * wi + ci * wr;
                cr = ncr;
            }
        }
    }
}

float SpectrumBandCenterHz(int band, int bandCount, float sampleRate) {
    if (bandCount <= 0 || sampleRate <= 0.0f) return 0.0f;
    const float fMax = std::min(kSpectrumMaxHz, sampleRate * 0.45f);
    const float fMin = std::min(kSpectrumMinHz, fMax * 0.5f);
    const float ratio = fMax / fMin;
    const float t = (static_cast<float>(std::clamp(band, 0, bandCount - 1)) + 0.5f) /
                    static_cast<float>(bandCount);
    return fMin * std::pow(ratio, t);
}

void SpectrumComputeDb(const float* samples, int n, float sampleRate, float* outDb, int bandCount) {
    if (!outDb || bandCount <= 0) return;
    for (int b = 0; b < bandCount; ++b) outDb[b] = -140.0f;
    if (!samples || n < 2 || sampleRate <= 0.0f) return;

    // 去直流：WASAPI loopback 混音常带 DC 偏置，会在最低频 bin 形成虚假高塔
    float mean = 0.0f;
    for (int i = 0; i < n; ++i) mean += samples[i];
    mean /= static_cast<float>(n);

    // Hann 窗 + 零初始化虚部
    std::vector<float> re(static_cast<size_t>(n));
    std::vector<float> im(static_cast<size_t>(n), 0.0f);
    const float denom = static_cast<float>(n - 1);
    for (int i = 0; i < n; ++i) {
        const float w = 0.5f - 0.5f * std::cos(2.0f * kPi * static_cast<float>(i) / denom);
        re[static_cast<size_t>(i)] = (samples[i] - mean) * w;
    }
    SpectrumFft(re.data(), im.data(), n);

    const int halfN = n / 2;
    const float fMax = std::min(kSpectrumMaxHz, sampleRate * 0.45f);
    const float fMin = std::min(kSpectrumMinHz, fMax * 0.5f);
    const float ratio = fMax / fMin;
    // 满幅正弦（A=1）在 N 点 Hann 窗下全带能量 sqrt(Σ|X|²) ≈ 0.433·N，据此校准成 dBFS
    const float refMag = 0.433f * static_cast<float>(n);
    const float binHz = sampleRate / static_cast<float>(n);

    for (int b = 0; b < bandCount; ++b) {
        const float f0 = fMin * std::pow(ratio, static_cast<float>(b) / static_cast<float>(bandCount));
        const float f1 = fMin * std::pow(ratio, static_cast<float>(b + 1) / static_cast<float>(bandCount));
        int lo = static_cast<int>(std::floor(f0 / binHz));
        int hi = static_cast<int>(std::ceil(f1 / binHz)) - 1;
        lo = std::clamp(lo, 1, std::max(1, halfN - 2));
        hi = std::clamp(hi, lo, halfN - 1);
        float sum = 0.0f;
        for (int k = lo; k <= hi; ++k) {
            const float rk = re[static_cast<size_t>(k)];
            const float ik = im[static_cast<size_t>(k)];
            sum += rk * rk + ik * ik;
        }
        const float mag = std::sqrt(sum) / refMag;
        const float fc = std::sqrt(f0 * f1);
        // 粉噪倾斜补偿：1kHz 以上每倍频程 +3dB（封顶 12dB），抵消音乐高频天生偏矮
        const float tilt = std::clamp(3.0f * std::log2(std::max(fc, 55.0f) / 1000.0f), 0.0f, 12.0f);
        outDb[b] = 20.0f * std::log10(mag + 1e-7f) + tilt;
    }
}

struct SpectrumCapture::Impl {
    std::thread thread;
    std::atomic<bool> stop{false};
    HWND notifyWnd = nullptr;
    UINT notifyMsg = 0;

    mutable std::mutex mutex;
    float bands[kSpectrumBands]{};
    uint64_t generation = 0;
    HANDLE wakeEvent = nullptr;  // Stop() 时 SetEvent 立即唤醒等待

    // 采集线程私有状态（Lume 风格动态）
    float cur[kSpectrumBands]{};
    float dbSm[kSpectrumBands]{};
    float targets[kSpectrumBands]{};
    float shaped[kSpectrumBands]{};
    float peakHold[kSpectrumBands]{};
    float fall[kSpectrumBands]{};
    float kick = 0.0f;
    float lowPrev = 0.0f;
    bool hasBaseline = false;
    std::vector<float> linear;  // kSpectrumFftSize 线性窗

    void ThreadMain();
    void Publish(const float* next);
    void ResetState();
    void ComputeBands(const float* ring, int ringPos, float sampleRate);
    void ApplyGravity(int b, float target);
};

void SpectrumCapture::Impl::ResetState() {
    std::memset(cur, 0, sizeof(cur));
    std::memset(dbSm, 0, sizeof(dbSm));
    std::memset(targets, 0, sizeof(targets));
    std::memset(shaped, 0, sizeof(shaped));
    std::memset(peakHold, 0, sizeof(peakHold));
    std::memset(fall, 0, sizeof(fall));
    kick = 0.0f;
    lowPrev = 0.0f;
    hasBaseline = false;
}

void SpectrumCapture::Impl::Publish(const float* next) {
    {
        std::lock_guard lk(mutex);
        bool changed = false;
        for (int i = 0; i < kSpectrumBands; ++i) {
            if (std::fabs(next[i] - bands[i]) > 0.004f) {
                changed = true;
                break;
            }
        }
        if (!changed) return;
        std::memcpy(bands, next, sizeof(bands));
        ++generation;
    }
    if (notifyWnd && notifyMsg) PostMessageW(notifyWnd, notifyMsg, static_cast<WPARAM>(generation), 0);
}

// Lume 风格动态：快起（指数趋近）+ 二次重力下落（cava gravity 同源）。
// 上升从当前显示高度平滑爬升；下落始终从最近显示峰值开始，目标小幅回升时不重置下落计时。
void SpectrumCapture::Impl::ApplyGravity(int b, float target) {
    const float c = cur[b];
    if (target > c) {
        const float next = c + (target - c) * kRiseK;
        peakHold[b] = next;
        fall[b] = 0.0f;
        cur[b] = next;
    } else {
        fall[b] += kFallStep;
        const float f = fall[b];
        const float g = 1.0f - f * f * kGravity;
        const float outV = g > 0.0f ? peakHold[b] * g : 0.0f;
        if (outV <= target) {
            cur[b] = target;
            peakHold[b] = target;
            fall[b] = 0.0f;
        } else {
            cur[b] = outV;
        }
    }
}

void SpectrumCapture::Impl::ComputeBands(const float* ring, int ringPos, float sampleRate) {
    constexpr int N = kSpectrumFftSize;
    for (int i = 0; i < N; ++i) {
        int idx = ringPos + i;
        if (idx >= N) idx -= N;
        linear[static_cast<size_t>(i)] = ring[idx];
    }
    float dbRaw[kSpectrumBands];
    SpectrumComputeDb(linear.data(), N, sampleRate, dbRaw, kSpectrumBands);

    float mx = -120.0f;
    for (int b = 0; b < kSpectrumBands; ++b) {
        if (dbRaw[b] > mx) mx = dbRaw[b];
    }
    if (mx < -55.0f) {  // 约 -55dBFS 以下视为静音：柱高落到最低底线
        kick = 0.0f;
        lowPrev = 0.0f;
        for (int b = 0; b < kSpectrumBands; ++b) ApplyGravity(b, kFloorTarget);
        return;
    }

    // dB 域时间平滑（快起慢落）：FFT 单帧幅度有 ±几 dB 抖动，平滑后峰形稳定、弹起连续
    const bool first = !hasBaseline;
    for (int b = 0; b < kSpectrumBands; ++b) {
        if (first) {
            dbSm[b] = dbRaw[b];
        } else {
            const float k = dbRaw[b] > dbSm[b] ? kDbRiseK : kDbFallK;
            dbSm[b] += (dbRaw[b] - dbSm[b]) * k;
        }
    }
    hasBaseline = true;

    // 低频鼓点冲击包络：低频端 4 个频段（约 55–80Hz）的平均电平突然抬升
    const float low = (dbSm[0] + dbSm[1] + dbSm[2] + dbSm[3]) * 0.25f;
    const float dLow = low - lowPrev;
    lowPrev = low;
    const float trigger = std::clamp((dLow - 1.2f) / 5.0f, 0.0f, 1.0f);
    kick = std::max(kick * 0.80f, trigger);

    float mxSm = -120.0f;
    for (int b = 0; b < kSpectrumBands; ++b) {
        if (dbSm[b] > mxSm) mxSm = dbSm[b];
    }

    // 相对「局部频谱包络」的对比度：每个频段和相邻 ±2 段的平均电平比较。
    // 只有比周围明显突出的峰（鼓点、贝斯基频、和弦泛音、高频瞬态）才冒头，
    // 平坦的宽带底噪 / 持续音地板自然伏底。
    for (int b = 0; b < kSpectrumBands; ++b) {
        float sum = 0.0f;
        for (int o = -2; o <= 2; ++o) sum += dbSm[std::clamp(b + o, 0, kSpectrumBands - 1)];
        const float contrast = dbSm[b] - sum / 5.0f;
        const float x = std::clamp((contrast - kContrastStartDb) / kContrastSpanDb, 0.0f, 1.0f);
        float target = kFloorTarget + 0.95f * std::pow(x, kGamma);
        // 低频段（约 55–80Hz）再叠加一路相对全帧峰值的电平映射：鼓点一响低频直接顶起
        if (b < 4) {
            const float lv = std::clamp((dbSm[b] - (mxSm - 14.0f)) / 14.0f, 0.0f, 1.0f);
            const float kickTarget = kFloorTarget + 0.95f * std::pow(lv, 1.5f);
            if (kickTarget > target) target = kickTarget;
        }
        targets[b] = target;
    }

    // 1-2-1 频段轴平滑（55%）：孤立单柱峰变成山丘
    const float kickEnv = kick;
    for (int b = 0; b < kSpectrumBands; ++b) {
        const float l = targets[b > 0 ? b - 1 : 0];
        const float r = targets[b < kSpectrumBands - 1 ? b + 1 : kSpectrumBands - 1];
        const float blur = l * 0.25f + targets[b] * 0.5f + r * 0.25f;
        float v = targets[b] * (1.0f - kBlurMix) + blur * kBlurMix;
        if (kickEnv > 0.001f) {
            // 鼓点轻弹：按柱子自身高度最多往上弹 14%，低频端略强、高频端略弱
            const float norm = static_cast<float>(b) / static_cast<float>(kSpectrumBands - 1);
            const float punch = kickEnv * (1.0f - 0.35f * norm);
            v = std::min(1.0f, v + v * 0.14f * punch);
        }
        shaped[b] = v;
    }
    for (int b = 0; b < kSpectrumBands; ++b) ApplyGravity(b, shaped[b]);
}

void SpectrumCapture::Impl::ThreadMain() {
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);

    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) {
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return;
    }
    wakeEvent = event;
    linear.assign(static_cast<size_t>(kSpectrumFftSize), 0.0f);
    while (!stop.load()) {
        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* device = nullptr;
        IAudioClient* client = nullptr;
        IAudioCaptureClient* capture = nullptr;
        WAVEFORMATEX* mix = nullptr;
        bool opened = false;
        bool failed = false;

        auto release = [&]() {
            if (capture) capture->Release();
            capture = nullptr;
            if (client) {
                client->Stop();
                client->Release();
            }
            client = nullptr;
            if (mix) CoTaskMemFree(mix);
            mix = nullptr;
            if (device) device->Release();
            device = nullptr;
            if (enumerator) enumerator->Release();
            enumerator = nullptr;
        };

        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                      reinterpret_cast<void**>(&enumerator));
        if (SUCCEEDED(hr) && enumerator) {
            hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        }
        if (SUCCEEDED(hr) && device) {
            hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client));
        }
        if (SUCCEEDED(hr) && client) {
            hr = client->GetMixFormat(&mix);
        }
        bool float32 = false;
        if (SUCCEEDED(hr) && mix) {
            if (mix->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && mix->wBitsPerSample == 32) {
                float32 = true;
            } else if (mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->wBitsPerSample == 32 &&
                       mix->cbSize >= 22) {
                const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mix);
                float32 = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != FALSE;
            }
        }
        if (float32) {
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, mix,
                                    nullptr);
        } else if (mix) {
            hr = E_FAIL;
        }
        if (SUCCEEDED(hr) && client) {
            hr = client->SetEventHandle(event);
        }
        if (SUCCEEDED(hr) && client) {
            hr = client->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&capture));
        }
        if (SUCCEEDED(hr) && client && capture) {
            hr = client->Start();
            opened = SUCCEEDED(hr);
        }

        if (!opened) {
            log::Line(L"Spectrum: audio endpoint unavailable (0x%08X), retrying", static_cast<unsigned>(hr));
            release();
            for (int i = 0; i < 40 && !stop.load(); ++i) Sleep(50);
            continue;
        }
        log::Line(L"Spectrum: loopback capture started (%lu Hz, %u ch)", static_cast<unsigned long>(mix->nSamplesPerSec),
                  static_cast<unsigned>(mix->nChannels));

        const float sampleRate = static_cast<float>(mix->nSamplesPerSec);
        const int channels = std::max<int>(1, mix->nChannels);
        ResetState();
        std::vector<float> ring(static_cast<size_t>(kSpectrumFftSize), 0.0f);
        int ringPos = 0;
        ULONGLONG lastFft = 0;
        ULONGLONG lastLoud = GetTickCount64();
        bool asleep = true;

        while (!stop.load() && !failed) {
            const DWORD w = WaitForSingleObject(event, kIdleWaitMs);
            if (stop.load()) break;
            if (w == WAIT_OBJECT_0) {
                UINT32 packet = 0;
                while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0) {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                        failed = true;
                        break;
                    }
                    const bool silentFlag = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    const auto* samples = reinterpret_cast<const float*>(data);
                    bool chunkLoud = false;
                    for (UINT32 f = 0; f < frames; ++f) {
                        float mono = 0.0f;
                        if (!silentFlag && samples) {
                            for (int c = 0; c < channels; ++c) {
                                mono += samples[f * static_cast<UINT32>(channels) + static_cast<UINT32>(c)];
                            }
                            mono /= static_cast<float>(channels);
                        }
                        if (mono > 0.0008f || mono < -0.0008f) chunkLoud = true;  // 超过约 -62dBFS 视为有声音
                        ring[static_cast<size_t>(ringPos)] = mono;
                        if (++ringPos == kSpectrumFftSize) ringPos = 0;
                    }
                    capture->ReleaseBuffer(frames);
                    if (chunkLoud) lastLoud = GetTickCount64();
                }
            }

            const ULONGLONG now = GetTickCount64();
            if (now - lastLoud > kSilenceMs) {
                // 静音：停止 FFT 计算，跳到 300ms 后一次性落零；有声音时自动唤醒
                if (!asleep) {
                    asleep = true;
                    ResetState();
                    Publish(cur);
                    log::Line(L"Spectrum: silent, capture idle");
                }
            } else {
                asleep = false;
                if (now - lastFft >= kFftIntervalMs) {
                    lastFft = now;
                    ComputeBands(ring.data(), ringPos, sampleRate);
                    Publish(cur);
                }
            }
        }
        ResetState();
        release();
        if (failed) {
            log::Line(L"Spectrum: audio device lost, reopening");
            for (int i = 0; i < 10 && !stop.load(); ++i) Sleep(100);
        }
    }
    wakeEvent = nullptr;
    CloseHandle(event);
    log::Line(L"Spectrum: capture stopped");
    if (SUCCEEDED(hrCom)) CoUninitialize();
}

SpectrumCapture::SpectrumCapture() : impl_(std::make_unique<Impl>()) {}

SpectrumCapture::~SpectrumCapture() { Stop(); }

bool SpectrumCapture::Start(HWND notifyWnd, UINT notifyMsg) {
    if (!impl_ || !notifyWnd || notifyMsg == 0) return false;
    if (impl_->thread.joinable()) return true;
    impl_->stop = false;
    impl_->notifyWnd = notifyWnd;
    impl_->notifyMsg = notifyMsg;
    {
        std::lock_guard lk(impl_->mutex);
        std::memset(impl_->bands, 0, sizeof(impl_->bands));
        impl_->generation = 0;
    }
    Impl* impl = impl_.get();
    impl_->thread = std::thread([impl]() { impl->ThreadMain(); });
    return true;
}

void SpectrumCapture::Stop() {
    if (!impl_ || !impl_->thread.joinable()) return;
    impl_->stop = true;
    if (impl_->wakeEvent) SetEvent(impl_->wakeEvent);
    impl_->thread.join();
}

bool SpectrumCapture::running() const noexcept { return impl_ && impl_->thread.joinable(); }

void SpectrumCapture::TakeBands(float* out, int count) const {
    if (!out || count <= 0) return;
    for (int i = 0; i < count; ++i) out[i] = 0.0f;
    if (!impl_) return;
    std::lock_guard lk(impl_->mutex);
    const int n = std::min(count, kSpectrumBands);
    std::memcpy(out, impl_->bands, sizeof(float) * static_cast<size_t>(n));
}

}  // namespace xs
