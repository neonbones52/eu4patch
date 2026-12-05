#include "Log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace {

std::mutex g_mutex;
FILE* g_log = nullptr;
FILE* g_csv = nullptr;

std::string gameDir() {
    char path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    std::string s(path);
    const auto slash = s.find_last_of("\\/");
    return slash == std::string::npos ? std::string(".") : s.substr(0, slash);
}

} // namespace

void logInit(bool withCsv) {
    std::lock_guard lock(g_mutex);
    if (!g_log) g_log = std::fopen((gameDir() + "\\EU4Perf.log").c_str(), "w");
    if (withCsv && !g_csv) g_csv = std::fopen((gameDir() + "\\EU4Perf.csv").c_str(), "w");
}

void logf(const char* fmt, ...) {
    std::lock_guard lock(g_mutex);
    if (!g_log) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, fmt);
    std::vfprintf(g_log, fmt, args);
    va_end(args);
    std::fputc('\n', g_log);
    std::fflush(g_log);
}

void csvf(const char* fmt, ...) {
    std::lock_guard lock(g_mutex);
    if (!g_csv) return;
    va_list args;
    va_start(args, fmt);
    std::vfprintf(g_csv, fmt, args);
    va_end(args);
    std::fputc('\n', g_csv);
    std::fflush(g_csv);
}
