#pragma once

#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xs {

// 当前系统媒体会话（SMTC）状态，由后台线程轮询后发布给 UI 线程。
struct MediaState {
    bool present = false;  // 是否有可用的媒体会话
    bool playing = false;
    std::wstring title;
    std::wstring artist;
    std::wstring app;  // 来源应用 AUMID

    bool operator==(const MediaState& o) const {
        return present == o.present && playing == o.playing && title == o.title && artist == o.artist && app == o.app;
    }
    bool operator!=(const MediaState& o) const { return !(*this == o); }
};

enum class MediaCommand {
    Previous = 1,
    PlayPause = 2,
    Next = 3,
};

// 截断过长的元数据（保留开头），单测覆盖。
std::wstring MediaTruncate(const std::wstring& text, size_t maxLen);

// 系统媒体会话监视器：专用 MTA 线程持有 WinRT 对象，每 ~1 秒查询一次
// GlobalSystemMediaTransportControlsSessionManager；状态变化时 PostMessage(notifyMsg)。
// 约定：UI 线程只调用 Start/Stop/TakeState/Command，全部非阻塞。
class MediaSessionMonitor {
public:
    MediaSessionMonitor();
    ~MediaSessionMonitor();

    MediaSessionMonitor(const MediaSessionMonitor&) = delete;
    MediaSessionMonitor& operator=(const MediaSessionMonitor&) = delete;

    bool Start(HWND notifyWnd, UINT notifyMsg);
    void Stop();
    bool running() const noexcept;

    MediaState TakeState() const;
    // 把控制命令排入队列，由后台线程调用 SMTC（上一首 / 播放暂停 / 下一首）。
    void Command(MediaCommand cmd);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace xs
