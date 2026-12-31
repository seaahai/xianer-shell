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
constexpr DWORD kIdleWaitMs = 120;       // 无音频事件时的等待粒度（同时用于静音衰减）
constexpr ULONGLONG kNotifyIntervalMs = 33;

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

void SpectrumComputeBands(const float* samples, int n, float sampleRate, float* outBands, int bandCount) {
    if (!outBands || bandCount <= 0) return;
    for (int b = 0; b < bandCount; ++b) outBands[b] = 0.0f;
    if (!samples || n < 2 || sampleRate <= 0.0f) return;

    // Hann 窗 + 零初始化虚部
    std::vector<float> re(static_cast<size_t>(n));
    std::vector<float> im(static_cast<size_t>(n), 0.0f);
    const float denom = static_cast<float>(n - 1);
    for (int i = 0; i < n; ++i) {
        const float w = 0.5f - 0.5f * std::cos(2.0f * kPi * static_cast<float>(i) / denom);
        re[static_cast<size_t>(i)] = samples[i] * w;
    }
    SpectrumFft(re.data(), im.data(), n);

    const int halfN = n / 2;
    const float maxHz = std::min(kSpectrumMaxHz, sampleRate * 0.48f);
    const float minHz = std::min(kSpectrumMinHz, maxHz * 0.5f);
    const float ratio = maxHz / minHz;
    // Hann 窗的相干增益是 0.5：单频满幅正弦的幅度归一化后应约为 1.0
    const float norm = 4.0f / static_cast<float>(n);

    for (int b = 0; b < bandCount; ++b) {
        const float f0 = minHz * std::pow(ratio, static_cast<float>(b) / static_cast<float>(bandCount));
        const float f1 = minHz * std::pow(ratio, static_cast<float>(b + 1) / static_cast<float>(bandCount));
        int k0 = static_cast<int>(std::floor(f0 * static_cast<float>(n) / sampleRate));
        int k1 = static_cast<int>(std::ceil(f1 * static_cast<float>(n) / sampleRate));
        k0 = std::clamp(k0, 1, halfN - 1);
        k1 = std::clamp(k1, k0 + 1, halfN);
        float peak = 0.0f;
        for (int k = k0; k < k1; ++k) {
            const float mag = std::sqrt(re[static_cast<size_t>(k)] * re[static_cast<size_t>(k)] +
                                        im[static_cast<size_t>(k)] * im[static_cast<size_t>(k)]) *
                              norm;
            if (mag > peak) peak = mag;
        }
        // 幅度 → 分贝 → 0..1（-60 dB 以下为 0）
        const float db = 20.0f * std::log10(std::max(peak, 1e-6f));
        outBands[b] = std::clamp((db + 60.0f) / 60.0f, 0.0f, 1.0f);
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

    void ThreadMain();
    void Publish(const float* next);
    void Clear();
};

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

void SpectrumCapture::Impl::Clear() {
    for (float& b : bands) b = 0.0f;
}

void SpectrumCapture::Impl::ThreadMain() {
    const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED | COINIT_DISABLE_OLE1DDE);

    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) {
        if (SUCCEEDED(hrCom)) CoUninitialize();
        return;
    }
    wakeEvent = event;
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
            // 设备不可用时低频重试，同时响应停止请求
            for (int i = 0; i < 40 && !stop.load(); ++i) Sleep(50);
            continue;
        }
        log::Line(L"Spectrum: loopback capture started (%lu Hz, %u ch)", static_cast<unsigned long>(mix->nSamplesPerSec),
                  static_cast<unsigned>(mix->nChannels));

        const float sampleRate = static_cast<float>(mix->nSamplesPerSec);
        const int channels = std::max<int>(1, mix->nChannels);
        std::vector<float> window(static_cast<size_t>(kSpectrumFftSize));
        int filled = 0;
        float smooth[kSpectrumBands]{};
        ULONGLONG lastNotify = 0;
        bool everHadData = false;
        ULONGLONG lastDataTick = GetTickCount64();

        while (!stop.load() && !failed) {
            const DWORD w = WaitForSingleObject(event, kIdleWaitMs);
            if (stop.load()) break;
            if (w == WAIT_OBJECT_0) {
                UINT32 packet = 0;
                bool gotFrames = false;
                while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet > 0) {
                    BYTE* data = nullptr;
                    UINT32 frames = 0;
                    DWORD flags = 0;
                    if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                        failed = true;
                        break;
                    }
                    const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                    const auto* samples = reinterpret_cast<const float*>(data);
                    for (UINT32 f = 0; f < frames; ++f) {
                        float mono = 0.0f;
                        if (!silent && samples) {
                            for (int c = 0; c < channels; ++c) mono += samples[f * static_cast<UINT32>(channels) + c];
                            mono /= static_cast<float>(channels);
                        } else {
                            mono = 0.0f;
                        }
                        window[static_cast<size_t>(filled++)] = mono;
                        if (filled == kSpectrumFftSize) {
                            float raw[kSpectrumBands];
                            SpectrumComputeBands(window.data(), kSpectrumFftSize, sampleRate, raw, kSpectrumBands);
                            for (int b = 0; b < kSpectrumBands; ++b) {
                                // 快攻慢放：新值立刻抬起，回落按 0.72/帧衰减
                                smooth[b] = std::max(raw[b], smooth[b] * 0.72f);
                            }
                            const ULONGLONG now = GetTickCount64();
                            if (now - lastNotify >= kNotifyIntervalMs) {
                                lastNotify = now;
                                Publish(smooth);
                            }
                            filled = 0;
                            gotFrames = true;
                        }
                    }
                    capture->ReleaseBuffer(frames);
                }
                if (gotFrames) {
                    everHadData = true;
                    lastDataTick = GetTickCount64();
                }
            } else {
                // 超时：系统暂无音频输出（loopback 不产生数据）。静音衰减，归零后停止通知（静止 = 不重绘）
                if (everHadData) {
                    bool any = false;
                    for (int b = 0; b < kSpectrumBands; ++b) {
                        smooth[b] *= 0.55f;
                        if (smooth[b] < 0.004f) smooth[b] = 0.0f;
                        if (smooth[b] > 0.0f) any = true;
                    }
                    Publish(smooth);
                    if (!any) {
                        everHadData = false;
                        log::Line(L"Spectrum: silent, capture idle");
                    }
                } else if (GetTickCount64() - lastDataTick > 500) {
                    Publish(smooth);  // 长期无数据，确保界面是零（只有确实不一致才通知）
                }
            }
        }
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
        impl_->Clear();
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
