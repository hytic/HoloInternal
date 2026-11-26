#pragma once
// Log()     -> console + holointernal.log (next to the DLL)
// LogFile() -> holointernal.log only (debug detail that would clutter the console)
// Every line is flushed immediately so the log survives a game crash.
#include <Windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <share.h>

namespace logging {
inline FILE*      file = nullptr;
inline std::mutex lock;

inline void Open(const char* path)
{
    // _SH_DENYNO: let other programs read the log while the game is running
    // (fopen_s opens it exclusively).
    file = _fsopen(path, "w", _SH_DENYNO);
}

inline void Close()
{
    std::lock_guard<std::mutex> g(lock);
    if (file) { fclose(file); file = nullptr; }
}

inline void Write(bool console, const char* fmt, va_list ap)
{
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);

    std::lock_guard<std::mutex> g(lock);
    if (console) {
        fputs(buf, stdout);
        fflush(stdout);
    }
    if (file) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(file, "%02d:%02d:%02d.%03d [t%lu] %s", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                GetCurrentThreadId(), buf);
        fflush(file);
    }
}
} // namespace logging

inline void Log(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    logging::Write(true, fmt, ap);
    va_end(ap);
}

inline void LogFile(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    logging::Write(false, fmt, ap);
    va_end(ap);
}

// Logs (file only) the first time this call site runs - progress markers in hot paths.
#define LOG_ONCE(...) do { static bool _once = false; if (!_once) { _once = true; LogFile(__VA_ARGS__); } } while (0)
