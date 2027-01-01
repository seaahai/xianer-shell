#include "services/quick_controls.h"

#include <windows.h>

#include <endpointvolume.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <mmdeviceapi.h>
#include <wlanapi.h>

#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "core/com_ptr.h"
#include "platform/log.h"

namespace xs {
namespace {

constexpr wchar_t kQuickClass[] = L"XianerShell.QuickCtl";
constexpr UINT kMsgRefresh = WM_APP + 21;
constexpr UINT kMsgWifiOn = WM_APP + 22;
constexpr UINT kMsgBtOn = WM_APP + 23;
constexpr UINT kMsgMute = WM_APP + 24;
constexpr UINT kMsgVolume = WM_APP + 25;
constexpr UINT kMsgBrightness = WM_APP + 26;
constexpr BYTE kVcpBrightness = 0x10;

std::wstring Utf8ToWide(const BYTE* data, size_t len) {
    if (!data || len == 0) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data), static_cast<int>(len), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(data), static_cast<int>(len), out.data(), n);
    return out;
}

}  // namespace

struct QuickControls::Impl {
    HWND notifyWnd = nullptr;
    UINT notifyMsg = 0;
    std::thread thread;
    std::atomic<HWND> threadWnd{nullptr};
    std::atomic<bool> running{false};
    mutable std::mutex mutex;
    QuickState state;
    bool volumeCoalesce = false;

    // ---- 音量（Core Audio）----
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IAudioEndpointVolume> endpoint;

    bool EnsureAudio() {
        if (endpoint) return true;
        const HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        (void)hrInit;
        if (!enumerator) {
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(enumerator.Put()));
            if (FAILED(hr) || !enumerator) return false;
        }
        ComPtr<IMMDevice> device;
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.Put())) || !device) return false;
        if (FAILED(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(endpoint.Put()))) ||
            !endpoint) {
            return false;
        }
        return true;
    }

    bool QueryAudio(float* volume, bool* muted) {
        if (!EnsureAudio()) return false;
        float v = 0.0f;
        BOOL m = FALSE;
        if (FAILED(endpoint->GetMasterVolumeLevelScalar(&v))) return false;
        if (FAILED(endpoint->GetMute(&m))) return false;
        *volume = std::clamp(v, 0.0f, 1.0f);
        *muted = m != FALSE;
        return true;
    }

    // ---- Wi-Fi（WLAN API）----
    struct WifiQuery {
        bool supported = false;
        bool on = false;
        std::wstring detail = L"不可用";
        GUID guid{};
        WLAN_PHY_RADIO_STATE phy{};
        bool hasPhy = false;
    };

    static WifiQuery QueryWifiInternal() {
        WifiQuery q;
        HANDLE handle = nullptr;
        DWORD negotiated = 0;
        if (WlanOpenHandle(2, nullptr, &negotiated, &handle) != ERROR_SUCCESS || !handle) return q;
        PWLAN_INTERFACE_INFO_LIST list = nullptr;
        if (WlanEnumInterfaces(handle, nullptr, &list) == ERROR_SUCCESS && list && list->dwNumberOfItems > 0) {
            const WLAN_INTERFACE_INFO& info = list->InterfaceInfo[0];
            q.supported = true;
            q.guid = info.InterfaceGuid;
            DWORD size = 0;
            void* data = nullptr;
            DWORD type = 0;
            if (WlanQueryInterface(handle, &info.InterfaceGuid, wlan_intf_opcode_radio_state, nullptr, &size, &data,
                                   nullptr) == ERROR_SUCCESS &&
                data && size >= sizeof(WLAN_RADIO_STATE)) {
                const auto* rs = static_cast<const WLAN_RADIO_STATE*>(data);
                if (rs->dwNumberOfPhys > 0) {
                    q.phy = rs->PhyRadioState[0];
                    q.hasPhy = true;
                    q.on = q.phy.dot11SoftwareRadioState == dot11_radio_state_on &&
                            q.phy.dot11HardwareRadioState == dot11_radio_state_on;
                }
                WlanFreeMemory(data);
            }
            (void)type;
            if (!q.on) {
                q.detail = L"已关闭";
            } else {
                data = nullptr;
                size = 0;
                if (WlanQueryInterface(handle, &info.InterfaceGuid, wlan_intf_opcode_current_connection, nullptr,
                                       &size, &data, nullptr) == ERROR_SUCCESS &&
                    data && size >= sizeof(WLAN_CONNECTION_ATTRIBUTES)) {
                    const auto* ca = static_cast<const WLAN_CONNECTION_ATTRIBUTES*>(data);
                    if (ca->isState == wlan_interface_state_connected && ca->wlanAssociationAttributes.dot11Ssid.uSSIDLength > 0 &&
                        ca->wlanAssociationAttributes.dot11Ssid.uSSIDLength <= 32) {
                        q.detail = Utf8ToWide(ca->wlanAssociationAttributes.dot11Ssid.ucSSID,
                                              ca->wlanAssociationAttributes.dot11Ssid.uSSIDLength);
                    } else {
                        q.detail = L"未连接";
                    }
                    WlanFreeMemory(data);
                } else {
                    q.detail = L"未连接";
                }
            }
        }
        if (list) WlanFreeMemory(list);
        WlanCloseHandle(handle, nullptr);
        return q;
    }

    static bool SetWifiInternal(bool on) {
        HANDLE handle = nullptr;
        DWORD negotiated = 0;
        if (WlanOpenHandle(2, nullptr, &negotiated, &handle) != ERROR_SUCCESS || !handle) return false;
        bool ok = false;
        PWLAN_INTERFACE_INFO_LIST list = nullptr;
        if (WlanEnumInterfaces(handle, nullptr, &list) == ERROR_SUCCESS && list && list->dwNumberOfItems > 0) {
            const WLAN_INTERFACE_INFO& info = list->InterfaceInfo[0];
            WLAN_PHY_RADIO_STATE phy{};
            phy.dwPhyIndex = 0;
            phy.dot11SoftwareRadioState = on ? dot11_radio_state_on : dot11_radio_state_off;
            phy.dot11HardwareRadioState = on ? dot11_radio_state_on : dot11_radio_state_off;
            ok = WlanSetInterface(handle, &info.InterfaceGuid, wlan_intf_opcode_radio_state, sizeof(phy), &phy,
                                  nullptr) == ERROR_SUCCESS;
        }
        if (list) WlanFreeMemory(list);
        WlanCloseHandle(handle, nullptr);
        return ok;
    }

    // ---- 蓝牙（WinRT Radio）----
    static bool QueryBtInternal(bool* on) {
        try {
            using namespace winrt::Windows::Devices::Radios;
            auto radios = Radio::GetRadiosAsync().get();
            for (auto const& r : radios) {
                if (r.Kind() == RadioKind::Bluetooth) {
                    *on = r.State() == RadioState::On;
                    return true;
                }
            }
        } catch (...) {
        }
        return false;
    }

    static bool SetBtInternal(bool on) {
        try {
            using namespace winrt::Windows::Devices::Radios;
            auto radios = Radio::GetRadiosAsync().get();
            for (auto const& r : radios) {
                if (r.Kind() == RadioKind::Bluetooth) {
                    const RadioAccessStatus st =
                        r.SetStateAsync(on ? RadioState::On : RadioState::Off).get();
                    return st == RadioAccessStatus::Allowed;
                }
            }
        } catch (...) {
        }
        return false;
    }

    // ---- 亮度（DDC/CI）----
    static HMONITOR PrimaryMonitor() { return MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY); }

    static bool QueryBrightnessInternal(int* current, int* maxValue) {
        const HMONITOR mon = PrimaryMonitor();
        DWORD count = 0;
        if (!GetNumberOfPhysicalMonitorsFromHMONITOR(mon, &count) || count == 0) return false;
        std::vector<PHYSICAL_MONITOR> mons(count);
        if (!GetPhysicalMonitorsFromHMONITOR(mon, count, mons.data())) return false;
        bool ok = false;
        for (DWORD i = 0; i < count && !ok; ++i) {
            DWORD cur = 0;
            DWORD mx = 0;
            if (GetVCPFeatureAndVCPFeatureReply(mons[i].hPhysicalMonitor, kVcpBrightness, nullptr, &cur, &mx) && mx > 0) {
                *current = std::clamp<int>(static_cast<int>(cur), 0, static_cast<int>(mx));
                *maxValue = static_cast<int>(mx);
                ok = true;
            }
        }
        DestroyPhysicalMonitors(count, mons.data());
        return ok;
    }

    static bool SetBrightnessInternal(int value) {
        const HMONITOR mon = PrimaryMonitor();
        DWORD count = 0;
        if (!GetNumberOfPhysicalMonitorsFromHMONITOR(mon, &count) || count == 0) return false;
        std::vector<PHYSICAL_MONITOR> mons(count);
        if (!GetPhysicalMonitorsFromHMONITOR(mon, count, mons.data())) return false;
        bool ok = false;
        for (DWORD i = 0; i < count && !ok; ++i) {
            DWORD cur = 0;
            DWORD mx = 0;
            if (GetVCPFeatureAndVCPFeatureReply(mons[i].hPhysicalMonitor, kVcpBrightness, nullptr, &cur, &mx) && mx > 0) {
                const int v = std::clamp(value, 0, static_cast<int>(mx));
                ok = SetVCPFeature(mons[i].hPhysicalMonitor, kVcpBrightness, static_cast<DWORD>(v)) != FALSE;
            }
        }
        DestroyPhysicalMonitors(count, mons.data());
        return ok;
    }

    void RefreshAll(bool notify) {
        QuickState next;
        // 音频
        {
            float vol = 0.0f;
            bool muted = false;
            next.audioOk = QueryAudio(&vol, &muted);
            next.volume = vol;
            next.muted = muted;
        }
        // Wi-Fi
        {
            const WifiQuery q = QueryWifiInternal();
            next.wifiSupported = q.supported;
            next.wifiOn = q.on;
            next.wifiDetail = q.supported ? q.detail : L"不可用";
        }
        // 蓝牙
        {
            bool on = false;
            if (QueryBtInternal(&on)) {
                next.btSupported = true;
                next.btOn = on;
                next.btDetail = on ? L"已开启" : L"已关闭";
            } else {
                next.btSupported = false;
                next.btOn = false;
                next.btDetail = L"不可用";
            }
        }
        // 亮度
        {
            int cur = 0;
            int mx = 0;
            if (QueryBrightnessInternal(&cur, &mx)) {
                next.brightnessOk = true;
                next.brightness = cur;
                next.brightnessMax = mx;
            }
        }
        {
            std::lock_guard lk(mutex);
            state = std::move(next);
        }
        if (notify && notifyWnd) PostMessageW(notifyWnd, notifyMsg, 0, 0);
    }

    void Publish() {
        if (notifyWnd) PostMessageW(notifyWnd, notifyMsg, 0, 0);
    }

    LRESULT Dispatch(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case kMsgRefresh:
                RefreshAll(true);
                return 0;
            case kMsgWifiOn: {
                const bool on = wp != 0;
                const bool ok = SetWifiInternal(on);
                log::Line(L"Quick: wifi %ls -> %ls", on ? L"on" : L"off", ok ? L"ok" : L"failed");
                // 无线电切换后连接状态稍晚才更新，稍等后再查一次
                Sleep(250);
                RefreshAll(true);
                return 0;
            }
            case kMsgBtOn: {
                const bool on = wp != 0;
                const bool ok = SetBtInternal(on);
                log::Line(L"Quick: bluetooth %ls -> %ls", on ? L"on" : L"off", ok ? L"ok" : L"failed");
                RefreshAll(true);
                return 0;
            }
            case kMsgMute: {
                const bool muted = wp != 0;
                if (EnsureAudio()) {
                    endpoint->SetMute(muted ? TRUE : FALSE, nullptr);
                }
                RefreshAll(true);
                return 0;
            }
            case kMsgVolume: {
                float v = 0.0f;
                std::memcpy(&v, &lp, sizeof(float));
                v = std::clamp(v, 0.0f, 1.0f);
                if (EnsureAudio()) {
                    endpoint->SetMasterVolumeLevelScalar(v, nullptr);
                    if (v > 0.0f) endpoint->SetMute(FALSE, nullptr);
                }
                // 拖动时只回读音量，避免每次都做一遍 Wi-Fi / 蓝牙 / 亮度查询
                float cur = v;
                bool muted = false;
                bool ok = QueryAudio(&cur, &muted);
                {
                    std::lock_guard lk(mutex);
                    if (ok) {
                        state.audioOk = true;
                        state.volume = cur;
                        state.muted = muted;
                    }
                }
                Publish();
                return 0;
            }
            case kMsgBrightness: {
                const int v = static_cast<int>(wp);
                const bool ok = SetBrightnessInternal(v);
                if (!ok) log::Line(L"Quick: brightness set %d failed", v);
                int cur = 0;
                int mx = 0;
                if (QueryBrightnessInternal(&cur, &mx)) {
                    std::lock_guard lk(mutex);
                    state.brightnessOk = true;
                    state.brightness = cur;
                    state.brightnessMax = mx;
                }
                Publish();
                return 0;
            }
            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;
            default:
                break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        Impl* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<Impl*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        return self ? self->Dispatch(hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }

    void ThreadMain() {
        // WinRT 蓝牙（Radio）需要初始化 apartments
        bool winrtOk = false;
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            winrtOk = true;
        } catch (...) {
        }
        (void)winrtOk;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &Impl::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kQuickClass;
        RegisterClassExW(&wc);
        HWND w = CreateWindowExW(0, kQuickClass, L"Xianer Quick", WS_POPUP, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                                 GetModuleHandleW(nullptr), this);
        if (!w) {
            log::Line(L"Quick: CreateWindowEx failed: %lu", GetLastError());
            return;
        }
        threadWnd.store(w);
        running.store(true);
        RefreshAll(true);
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        running.store(false);
        threadWnd.store(nullptr);
        endpoint.Reset();
        enumerator.Reset();
    }
};

QuickControls::QuickControls() : impl_(std::make_unique<Impl>()) {}

QuickControls::~QuickControls() { Stop(); }

bool QuickControls::Start(HWND notifyWnd, UINT notifyMsg) {
    if (!impl_) return false;
    if (impl_->thread.joinable()) return true;
    impl_->notifyWnd = notifyWnd;
    impl_->notifyMsg = notifyMsg;
    impl_->thread = std::thread([this] { impl_->ThreadMain(); });
    return true;
}

void QuickControls::Stop() {
    if (!impl_) return;
    if (!impl_->thread.joinable()) return;
    const HWND w = impl_->threadWnd.load();
    if (w) PostMessageW(w, WM_CLOSE, 0, 0);
    impl_->thread.join();
    impl_->notifyWnd = nullptr;
}

bool QuickControls::running() const noexcept { return impl_ && impl_->running.load(); }

void QuickControls::RequestRefresh() {
    if (!impl_) return;
    const HWND w = impl_->threadWnd.load();
    if (w) PostMessageW(w, kMsgRefresh, 0, 0);
}

void QuickControls::SetWifiEnabled(bool on) {
    if (!impl_) return;
    const HWND w = impl_->threadWnd.load();
    if (w) PostMessageW(w, kMsgWifiOn, on ? 1 : 0, 0);
}

void QuickControls::SetBluetoothEnabled(bool on) {
    if (!impl_) return;
    const HWND w = impl_->threadWnd.load();
    if (w) PostMessageW(w, kMsgBtOn, on ? 1 : 0, 0);
}

void QuickControls::SetMuted(bool muted) {
    if (!impl_) return;
    const HWND w = impl_->threadWnd.load();
    if (w) PostMessageW(w, kMsgMute, muted ? 1 : 0, 0);
}

void QuickControls::SetVolume(float volume) {
    if (!impl_) return;
    const HWND w = impl_->threadWnd.load();
    if (!w) return;
    LPARAM lp = 0;
    std::memcpy(&lp, &volume, sizeof(float));
    PostMessageW(w, kMsgVolume, 0, lp);
}

void QuickControls::SetBrightness(int value) {
    if (!impl_) return;
    const HWND w = impl_->threadWnd.load();
    if (w) PostMessageW(w, kMsgBrightness, static_cast<WPARAM>(value), 0);
}

bool QuickControls::Snapshot(QuickState* out) const {
    if (!impl_ || !out) return false;
    std::lock_guard lk(impl_->mutex);
    *out = impl_->state;
    return true;
}

}  // namespace xs
