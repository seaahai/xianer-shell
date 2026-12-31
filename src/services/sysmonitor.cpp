#include "services/sysmonitor.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <windows.h>
#include <iphlpapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace xs {

std::wstring FormatNetRate(double bytesPerSec) {
    if (!(bytesPerSec > 0.0)) return L"0 B/s";
    wchar_t buf[64]{};
    if (bytesPerSec < 1024.0) {
        swprintf_s(buf, L"%llu B/s", static_cast<unsigned long long>(bytesPerSec + 0.5));
    } else if (bytesPerSec < 1024.0 * 1024.0) {
        const double v = bytesPerSec / 1024.0;
        swprintf_s(buf, v >= 100.0 ? L"%.0f KB/s" : L"%.1f KB/s", v);
    } else if (bytesPerSec < 1024.0 * 1024.0 * 1024.0) {
        const double v = bytesPerSec / (1024.0 * 1024.0);
        swprintf_s(buf, v >= 100.0 ? L"%.0f MB/s" : L"%.1f MB/s", v);
    } else {
        swprintf_s(buf, L"%.1f GB/s", bytesPerSec / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

namespace {

uint64_t FileTimeToU64(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

bool ReadNetTotals(uint64_t& inBytes, uint64_t& outBytes) {
    inBytes = 0;
    outBytes = 0;
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) return false;
    bool any = false;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& row = table->Table[i];
        if (row.OperStatus != IfOperStatusUp) continue;
        if (row.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        inBytes += row.InOctets;
        outBytes += row.OutOctets;
        any = true;
    }
    FreeMibTable(table);
    return any;
}

}  // namespace

SystemStats SystemMonitor::Sample() {
    SystemStats s;

    // CPU：GetSystemTimes 的 kernel 时间包含 idle
    FILETIME idleFt{}, kernelFt{}, userFt{};
    if (GetSystemTimes(&idleFt, &kernelFt, &userFt)) {
        const uint64_t idle = FileTimeToU64(idleFt);
        const uint64_t kernel = FileTimeToU64(kernelFt);
        const uint64_t user = FileTimeToU64(userFt);
        if (hasPrev_ && kernel >= prevKernel_ && user >= prevUser_ && idle >= prevIdle_) {
            const uint64_t dKernel = kernel - prevKernel_;
            const uint64_t dUser = user - prevUser_;
            const uint64_t dIdle = idle - prevIdle_;
            const uint64_t total = dKernel + dUser;
            if (total > 0) {
                const uint64_t busy = (dKernel > dIdle ? dKernel - dIdle : 0) + dUser;
                s.cpuPercent = std::clamp(static_cast<float>(static_cast<double>(busy) * 100.0 / static_cast<double>(total)),
                                          0.0f, 100.0f);
            }
        }
        prevIdle_ = idle;
        prevKernel_ = kernel;
        prevUser_ = user;
    }

    // 内存
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        s.memPercent = static_cast<float>(ms.dwMemoryLoad);
        s.memTotalMB = ms.ullTotalPhys / (1024ULL * 1024ULL);
        s.memUsedMB = (ms.ullTotalPhys - ms.ullAvailPhys) / (1024ULL * 1024ULL);
    }

    // 网络吞吐：两次采样的字节差 / 时间差
    uint64_t inBytes = 0;
    uint64_t outBytes = 0;
    const uint64_t nowMs = GetTickCount64();
    if (ReadNetTotals(inBytes, outBytes)) {
        if (hasPrev_ && nowMs > prevTickMs_ && inBytes >= prevIn_ && outBytes >= prevOut_) {
            const double dt = static_cast<double>(nowMs - prevTickMs_) / 1000.0;
            if (dt > 0.05) {
                s.netRecvBytesPerSec = static_cast<double>(inBytes - prevIn_) / dt;
                s.netSendBytesPerSec = static_cast<double>(outBytes - prevOut_) / dt;
            }
        }
        prevIn_ = inBytes;
        prevOut_ = outBytes;
    }
    prevTickMs_ = nowMs;
    hasPrev_ = true;
    return s;
}

}  // namespace xs
