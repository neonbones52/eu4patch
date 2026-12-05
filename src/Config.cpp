#include "Config.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <string>

namespace perf {
namespace {

std::string iniPath() {
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string s(exe);
    return s.substr(0, s.find_last_of("\\/")) + "\\EU4Perf.ini";
}

std::string read(const std::string& ini, const char* key, const char* defaultValue) {
    char buf[64] = {};
    GetPrivateProfileStringA("patches", key, "", buf, sizeof buf, ini.c_str());
    if (!buf[0]) {
        WritePrivateProfileStringA("patches", key, defaultValue, ini.c_str());
        return defaultValue;
    }
    return buf;
}

} // namespace

Config loadConfig() {
    const std::string ini = iniPath();
    Config c;
    c.traditionRefresh = std::atoi(read(ini, "tradition_refresh", "0").c_str()) != 0;
    c.speed5FrameInterval = static_cast<float>(std::atof(read(ini, "speed5_frame_interval", "0.25").c_str()));
    c.daysPerFrame = std::clamp(std::atoi(read(ini, "days_per_frame", "3").c_str()), 1, 10);
    c.diplomacyChangeMonthly = std::atoi(read(ini, "diplomacy_change_monthly", "1").c_str()) != 0;
    c.estatesMonthlyValidity = std::atoi(read(ini, "estates_monthly_validity", "1").c_str()) != 0;
    c.monthlySkipDeadTags = std::atoi(read(ini, "monthly_skip_dead_tags", "1").c_str()) != 0;
    c.prefetch = std::atoi(read(ini, "prefetch", "1").c_str()) != 0;
    c.measure = std::atoi(read(ini, "measure", "0").c_str()) != 0;
    return c;
}

} // namespace perf
