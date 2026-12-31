#include "platform/log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace xs::log {
namespace {

std::mutex g_mu;
std::wstring g_path;

}  // namespace

void Init() {
    wchar_t local[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;

    std::wstring dir = std::wstring(local) + L"\\XianerShell";
    CreateDirectoryW(dir.c_str(), nullptr);
    g_path = dir + L"\\shell.log";
}

void Line(const wchar_t* fmt, ...) {
    wchar_t buf[1024]{};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t line[1200]{};
    _snwprintf_s(line, _countof(line), _TRUNCATE, L"[%02u:%02u:%02u.%03u] %s\r\n",
                 st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, buf);

    OutputDebugStringW(line);

    std::lock_guard lk(g_mu);
    if (g_path.empty()) return;

    char utf8[2400]{};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), nullptr, nullptr);
    if (bytes <= 1) return;

    HANDLE h = CreateFileW(g_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, utf8, static_cast<DWORD>(bytes - 1), &written, nullptr);
    CloseHandle(h);
}

}  // namespace xs::log
