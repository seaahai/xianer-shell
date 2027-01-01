#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace xs {

// 一次系统监控采样（CPU 占用、内存、网络吞吐、磁盘吞吐）。
struct SystemStats {
    float cpuPercent = 0.0f;            // 0..100，全部逻辑处理器平均
    float memPercent = 0.0f;            // 0..100
    uint64_t memUsedMB = 0;
    uint64_t memTotalMB = 0;
    double netRecvBytesPerSec = 0.0;
    double netSendBytesPerSec = 0.0;
    double diskReadBytesPerSec = 0.0;   // 全部物理磁盘合计（PDH PhysicalDisk _Total）
    double diskWriteBytesPerSec = 0.0;

    bool operator==(const SystemStats& o) const {
        return cpuPercent == o.cpuPercent && memPercent == o.memPercent && memUsedMB == o.memUsedMB &&
               memTotalMB == o.memTotalMB && netRecvBytesPerSec == o.netRecvBytesPerSec &&
               netSendBytesPerSec == o.netSendBytesPerSec && diskReadBytesPerSec == o.diskReadBytesPerSec &&
               diskWriteBytesPerSec == o.diskWriteBytesPerSec;
    }
    bool operator!=(const SystemStats& o) const { return !(*this == o); }
};

// "0 B/s" / "512 B/s" / "1.2 KB/s" / "3.4 MB/s"（按 1024 进位）。纯函数，单测覆盖。
std::wstring FormatNetRate(double bytesPerSec);

// 带状态的采样器：CPU、网络与磁盘速率需要两次采样的差值，第一次调用返回 0 速率。
// 磁盘速率来自 PDH（\PhysicalDisk(_Total)\Disk Read/Write Bytes/sec），计数器不可用时保持 0。
class SystemMonitor {
public:
    SystemMonitor();
    ~SystemMonitor();

    SystemMonitor(const SystemMonitor&) = delete;
    SystemMonitor& operator=(const SystemMonitor&) = delete;

    SystemStats Sample();

private:
    struct PdhState;
    void EnsurePdh();

    std::unique_ptr<PdhState> pdh_;
    bool hasPrev_ = false;
    uint64_t prevIdle_ = 0;
    uint64_t prevKernel_ = 0;
    uint64_t prevUser_ = 0;
    uint64_t prevIn_ = 0;
    uint64_t prevOut_ = 0;
    uint64_t prevTickMs_ = 0;
};

}  // namespace xs
