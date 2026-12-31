#include "services/media_session.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>

#include <chrono>
#include <utility>

#include "platform/log.h"

namespace xs {

std::wstring MediaTruncate(const std::wstring& text, size_t maxLen) {
    if (maxLen == 0) return {};
    if (text.size() <= maxLen) return text;
    if (maxLen <= 3) return text.substr(0, maxLen);
    return text.substr(0, maxLen - 1) + L"…";
}

struct MediaSessionMonitor::Impl {
    std::thread thread;
    std::atomic<bool> stop{false};
    HWND notifyWnd = nullptr;
    UINT notifyMsg = 0;

    mutable std::mutex mutex;
    std::condition_variable cv;
    MediaState state;
    std::vector<MediaCommand> commands;
    uint64_t generation = 0;

    using Manager = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
    using Session = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
    using PlaybackStatus = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;

    void ThreadMain();
    void Publish(const MediaState& next);
    void RunCommand(Manager& manager, MediaCommand cmd);
};

void MediaSessionMonitor::Impl::Publish(const MediaState& next) {
    bool changed = false;
    {
        std::lock_guard lk(mutex);
        if (next != state) {
            state = next;
            ++generation;
            changed = true;
        }
    }
    if (!changed) return;
    if (next.present) {
        log::Line(L"Media: %ls '%ls' - '%ls' (%ls)", next.playing ? L"playing" : L"paused", next.title.c_str(),
                  next.artist.c_str(), next.app.c_str());
    } else {
        log::Line(L"Media: no session");
    }
    if (notifyWnd && notifyMsg) PostMessageW(notifyWnd, notifyMsg, static_cast<WPARAM>(generation), 0);
}

void MediaSessionMonitor::Impl::RunCommand(Manager& manager, MediaCommand cmd) {
    try {
        auto session = manager.GetCurrentSession();
        if (!session) return;
        bool ok = false;
        switch (cmd) {
            case MediaCommand::Previous:
                ok = session.TrySkipPreviousAsync().get();
                break;
            case MediaCommand::PlayPause:
                ok = session.TryTogglePlayPauseAsync().get();
                break;
            case MediaCommand::Next:
                ok = session.TrySkipNextAsync().get();
                break;
        }
        log::Line(L"Media: command %d -> %ls", static_cast<int>(cmd), ok ? L"ok" : L"failed");
    } catch (const winrt::hresult_error& e) {
        log::Line(L"Media: command %d failed (0x%08X)", static_cast<int>(cmd), static_cast<unsigned>(e.code()));
    } catch (...) {
        log::Line(L"Media: command %d failed", static_cast<int>(cmd));
    }
}

void MediaSessionMonitor::Impl::ThreadMain() {
    bool apartment = false;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        apartment = true;
    } catch (...) {
        log::Line(L"Media: init_apartment failed");
    }

    Manager manager{nullptr};
    bool managerTried = false;
    auto lastAttempt = std::chrono::steady_clock::time_point{};

    while (!stop.load()) {
        // 管理器创建失败时（服务未就绪）每 10 秒重试一次
        if (!manager && (!managerTried || std::chrono::steady_clock::now() - lastAttempt > std::chrono::seconds(10))) {
            managerTried = true;
            lastAttempt = std::chrono::steady_clock::now();
            try {
                manager = Manager::RequestAsync().get();
            } catch (const winrt::hresult_error& e) {
                manager = nullptr;
                log::Line(L"Media: session manager unavailable (0x%08X)", static_cast<unsigned>(e.code()));
            } catch (...) {
                manager = nullptr;
            }
        }

        if (manager) {
            try {
                MediaState next;
                auto session = manager.GetCurrentSession();
                if (session) {
                    next.present = true;
                    const auto info = session.GetPlaybackInfo();
                    next.playing = info.PlaybackStatus() == PlaybackStatus::Playing;
                    auto props = session.TryGetMediaPropertiesAsync().get();
                    next.title = MediaTruncate(std::wstring(props.Title().c_str()), 80);
                    next.artist = MediaTruncate(std::wstring(props.Artist().c_str()), 64);
                    next.app = MediaTruncate(std::wstring(session.SourceAppUserModelId().c_str()), 96);
                    if (next.title.empty()) next.title = next.artist.empty() ? L"正在播放" : next.artist;
                }
                Publish(next);
            } catch (const winrt::hresult_error& e) {
                log::Line(L"Media: query failed (0x%08X)", static_cast<unsigned>(e.code()));
                Publish(MediaState{});
            } catch (...) {
                Publish(MediaState{});
            }
        } else {
            Publish(MediaState{});
        }

        // 等待 1 秒；期间有待执行命令或停止请求会被提前唤醒，快路径排队连续处理命令
        for (;;) {
            std::vector<MediaCommand> pending;
            {
                std::unique_lock lk(mutex);
                cv.wait_for(lk, std::chrono::milliseconds(1000), [this] { return stop.load() || !commands.empty(); });
                pending.swap(commands);
            }
            if (!pending.empty() && manager) {
                for (MediaCommand c : pending) RunCommand(manager, c);
                // 命令执行完后立刻再查一次状态，让界面尽快反映播放/暂停变化
                try {
                    MediaState next;
                    auto session = manager.GetCurrentSession();
                    if (session) {
                        next.present = true;
                        next.playing = session.GetPlaybackInfo().PlaybackStatus() == PlaybackStatus::Playing;
                        auto props = session.TryGetMediaPropertiesAsync().get();
                        next.title = MediaTruncate(std::wstring(props.Title().c_str()), 80);
                        next.artist = MediaTruncate(std::wstring(props.Artist().c_str()), 64);
                        next.app = MediaTruncate(std::wstring(session.SourceAppUserModelId().c_str()), 96);
                        if (next.title.empty()) next.title = next.artist.empty() ? L"正在播放" : next.artist;
                    }
                    Publish(next);
                } catch (...) {
                    Publish(MediaState{});
                }
                continue;  // 可能有新命令进来
            }
            if (stop.load()) break;
            if (pending.empty()) break;  // 1 秒到点，回到外层重新查询
        }
    }

    manager = nullptr;
    log::Line(L"Media: monitor stopped");
    if (apartment) {
        try {
            winrt::uninit_apartment();
        } catch (...) {
        }
    }
}

MediaSessionMonitor::MediaSessionMonitor() : impl_(std::make_unique<Impl>()) {}

MediaSessionMonitor::~MediaSessionMonitor() { Stop(); }

bool MediaSessionMonitor::Start(HWND notifyWnd, UINT notifyMsg) {
    if (!impl_ || !notifyWnd || notifyMsg == 0) return false;
    if (impl_->thread.joinable()) return true;
    impl_->stop = false;
    impl_->notifyWnd = notifyWnd;
    impl_->notifyMsg = notifyMsg;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->commands.clear();
        impl_->state = MediaState{};
    }
    Impl* impl = impl_.get();
    impl_->thread = std::thread([impl]() { impl->ThreadMain(); });
    return true;
}

void MediaSessionMonitor::Stop() {
    if (!impl_ || !impl_->thread.joinable()) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->stop = true;
    }
    impl_->cv.notify_all();
    impl_->thread.join();
}

bool MediaSessionMonitor::running() const noexcept { return impl_ && impl_->thread.joinable(); }

MediaState MediaSessionMonitor::TakeState() const {
    if (!impl_) return {};
    std::lock_guard lk(impl_->mutex);
    return impl_->state;
}

void MediaSessionMonitor::Command(MediaCommand cmd) {
    if (!impl_) return;
    {
        std::lock_guard lk(impl_->mutex);
        impl_->commands.push_back(cmd);
    }
    impl_->cv.notify_all();
}

}  // namespace xs
