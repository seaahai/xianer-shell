#pragma once

#include <cstdint>
#include <string>

namespace xs {

// 一次系统监控采样（CPU 占用、内存、网络吞吐）。
struct SystemStats {
    float cpuPercent = 0.0f;            // 0..100，全部逻辑处理器平均
    float memPercent = 0.0f;            // 0..100
    uint64_t memUsedMB = 0;
    uint64_t memTotalMB = 0;
    double netRecvBytesPerSec = 0.0;
    double netSendBytesPerSec = 0.0;

    bool operator==(const SystemStats& o) const {
        return cpuPercent == o.cpuPercent && memPercent == o.memPercent && memUsedMB == o.memUsedMB &&
               memTotalMB == o.memTotalMB && netRecvBytesPerSec == o.netRecvBytesPerSec &&
               netSendBytesPerSec == o.netSendBytesPerSec;
    }
    bool operator!=(const SystemStats& o) const { return !(*this == o); }
};

// "0 B/s" / "512 B/s" / "1.2 KB/s" / "3.4 MB/s"（按 1024 进位）。纯函数，单测覆盖。
std::wstring FormatNetRate(double bytesPerSec);

// 带状态的采样器：CPU 与网络需要两次采样的差值，第一次调用返回 0 速率。
class SystemMonitor {
public:
    SystemStats Sample();

private:
    bool hasPrev_ = false;
    uint64_t prevIdle_ = 0;
    uint64_t prevKernel_ = 0;
    uint64_t prevUser_ = 0;
    uint64_t prevIn_ = 0;
    uint64_t prevOut_ = 0;
    uint64_t prevTickMs_ = 0;
};

}  // namespace xs
