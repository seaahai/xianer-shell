#include "services/media_session.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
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

    // 封面缓存：同一首歌（标题/歌手/应用相同）复用同一份字节，避免每秒重复拉取
    std::wstring artKey;
    MediaArt artCache;
    std::wstring lastAumid_;  // 上次选中的会话（应用 AUMID），多会话时保持选择稳定
    std::wstring lastSessionsSig_;  // 上次枚举到的会话集合摘要（变化时写日志便于排查）

    using Manager = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
    using Session = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
    using PlaybackStatus = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;
    using MediaProperties = winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionMediaProperties;

    void ThreadMain();
    void Publish(const MediaState& next);
    void RunCommand(Manager& manager, MediaCommand cmd);
    MediaState QueryState(Manager& manager);
    MediaArt FetchArt(const MediaProperties& props);
};

namespace {

int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

MediaArt MediaSessionMonitor::Impl::FetchArt(const MediaProperties& props) {
    try {
        auto thumb = props.Thumbnail();
        if (!thumb) return nullptr;
        auto stream = thumb.OpenReadAsync().get();
        if (!stream) return nullptr;
        const uint64_t size = stream.Size();
        if (size == 0 || size > 8ull * 1024 * 1024) return nullptr;
        winrt::Windows::Storage::Streams::DataReader reader(stream);
        const uint32_t loaded = reader.LoadAsync(static_cast<uint32_t>(size)).get();
        if (loaded == 0) return nullptr;
        auto bytes = std::make_shared<std::vector<uint8_t>>(loaded);
        reader.ReadBytes(winrt::array_view<uint8_t>(bytes->data(), static_cast<uint32_t>(bytes->size())));
        return bytes;
    } catch (const winrt::hresult_error&) {
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

MediaState MediaSessionMonitor::Impl::QueryState(Manager& manager) {
    MediaState next;
    // 枚举所有 SMTC 会话再挑选：多播放器（网易云 + 浏览器标签等）并存时 GetCurrentSession()
    // 经常返回 null 或停留在旧会话上；按「正在播放 > 上次选择的应用 > 有标题」优先挑选。
    struct Cand {
        Session session{nullptr};
        bool playing = false;
        bool propsOk = false;
        MediaProperties props{nullptr};
        std::wstring aumid;
        std::wstring title;
        std::wstring artist;
    };
    std::vector<Cand> cands;
    const auto addCand = [&cands](const Session& s) {
        if (!s) return;
        Cand c;
        c.session = s;
        try {
            c.playing = s.GetPlaybackInfo().PlaybackStatus() == PlaybackStatus::Playing;
        } catch (...) {
            c.playing = false;
        }
        try {
            c.aumid = s.SourceAppUserModelId().c_str();
        } catch (...) {
        }
        try {
            c.props = s.TryGetMediaPropertiesAsync().get();
            c.propsOk = true;
            c.title = MediaTruncate(std::wstring(c.props.Title().c_str()), 80);
            c.artist = MediaTruncate(std::wstring(c.props.Artist().c_str()), 64);
        } catch (...) {
        }
        cands.push_back(std::move(c));
    };
    long sessionsError = 0;
    try {
        auto sessions = manager.GetSessions();
        const uint32_t n = sessions.Size();
        for (uint32_t i = 0; i < n; ++i) addCand(sessions.GetAt(i));
    } catch (const winrt::hresult_error& e) {
        sessionsError = static_cast<long>(e.code());
    } catch (...) {
        sessionsError = -1;
    }
    {
        std::wstring sig;
        for (const auto& c : cands) {
            sig += c.aumid;
            sig += c.playing ? L":playing:" : L":idle:";
            sig += c.title;
            sig += L"; ";
        }
        if (sessionsError) sig += L"err=" + std::to_wstring(sessionsError);
        if (sig != lastSessionsSig_) {
            lastSessionsSig_ = sig;
            log::Line(L"Media: sessions %zu [%ls]", cands.size(), sig.c_str());
        }
    }
    if (cands.empty()) {
        try {
            addCand(manager.GetCurrentSession());
        } catch (...) {
        }
    }
    if (cands.empty()) {
        lastAumid_.clear();
        return next;
    }

    int pick = -1;
    {
        int playLast = -1, playTitle = -1, playAny = -1, lastTitle = -1, lastAny = -1, anyTitle = -1;
        for (int i = 0; i < static_cast<int>(cands.size()); ++i) {
            const Cand& c = cands[static_cast<size_t>(i)];
            const bool isLast = !lastAumid_.empty() && c.aumid == lastAumid_;
            if (c.playing) {
                if (isLast && playLast < 0) playLast = i;
                if (!c.title.empty() && playTitle < 0) playTitle = i;
                if (playAny < 0) playAny = i;
            }
            if (isLast) {
                if (!c.title.empty() && lastTitle < 0) lastTitle = i;
                if (lastAny < 0) lastAny = i;
            }
            if (!c.title.empty() && anyTitle < 0) anyTitle = i;
        }
        pick = playLast >= 0   ? playLast
               : playTitle >= 0 ? playTitle
               : playAny >= 0   ? playAny
               : lastTitle >= 0 ? lastTitle
               : lastAny >= 0   ? lastAny
               : anyTitle >= 0  ? anyTitle
                                : 0;
    }

    const Cand& c = cands[static_cast<size_t>(pick)];
    lastAumid_ = c.aumid;
    next.present = true;
    next.playing = c.playing;
    next.title = c.title.empty() ? (c.artist.empty() ? L"正在播放" : c.artist) : c.title;
    next.artist = c.artist;
    next.app = c.aumid;

    try {
        const auto timeline = c.session.GetTimelineProperties();
        const auto ms = [](winrt::Windows::Foundation::TimeSpan ts) {
            return std::chrono::duration_cast<std::chrono::milliseconds>(ts).count();
        };
        const int64_t dur = ms(timeline.EndTime() - timeline.StartTime());
        if (dur > 0) {
            next.durationMs = dur;
            next.positionMs = std::clamp<int64_t>(ms(timeline.Position() - timeline.StartTime()), 0, dur);
            next.positionStampMs = SteadyNowMs();
        }
    } catch (const winrt::hresult_error&) {
        // 某些应用不提供时间轴，保持 0（界面显示占位）
    } catch (...) {
    }

    std::wstring key = next.title + L"|" + next.artist + L"|" + next.app;
    if (key != artKey) {
        artKey = key;
        artCache = c.propsOk ? FetchArt(c.props) : nullptr;
    }
    next.art = artCache;
    return next;
}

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
        log::Line(L"Media: %ls '%ls' - '%ls' (%ls) %llds/%llds art=%zu", next.playing ? L"playing" : L"paused",
                  next.title.c_str(), next.artist.c_str(), next.app.c_str(),
                  static_cast<long long>(next.durationMs / 1000), static_cast<long long>(next.positionMs / 1000),
                  next.art ? next.art->size() : 0);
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
                Publish(QueryState(manager));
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
                    Publish(QueryState(manager));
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
        impl_->artKey.clear();
        impl_->artCache.reset();
        impl_->lastAumid_.clear();
        impl_->lastSessionsSig_.clear();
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
