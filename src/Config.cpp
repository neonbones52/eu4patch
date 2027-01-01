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

// A key that is not written when missing: a switch for checking, not for players.
std::string readHidden(const std::string& ini, const char* key, const char* defaultValue) {
    char buf[64] = {};
    GetPrivateProfileStringA("patches", key, defaultValue, buf, sizeof buf, ini.c_str());
    return buf;
}

} // namespace

Config loadConfig() {
    const std::string ini = iniPath();
    Config c;
    c.traditionRefresh = std::atoi(read(ini, "tradition_refresh", "1").c_str()) != 0;
    c.speed5FrameInterval = static_cast<float>(std::atof(read(ini, "speed5_frame_interval", "0.5").c_str()));
    c.daysPerFrame = std::clamp(std::atoi(read(ini, "days_per_frame", "1").c_str()), 1, 10);
    c.diplomacyChangeMonthly = std::atoi(read(ini, "diplomacy_change_monthly", "1").c_str()) != 0;
    c.estatesMonthlyValidity = std::atoi(read(ini, "estates_monthly_validity", "1").c_str()) != 0;
    c.monthlySkipDeadTags = std::atoi(read(ini, "monthly_skip_dead_tags", "1").c_str()) != 0;
    c.workSpread = std::atoi(read(ini, "work_spread", "1").c_str()) != 0;
    c.prefetch = std::atoi(read(ini, "prefetch", "1").c_str()) != 0;
    c.startup = std::atoi(read(ini, "startup", "1").c_str()) != 0;
    c.startupVerify = std::atoi(readHidden(ini, "startup_verify", "0").c_str()) != 0;
    c.saves = std::atoi(read(ini, "saves", "1").c_str()) != 0;
    c.savesVerify = std::atoi(readHidden(ini, "saves_verify", "0").c_str()) != 0;
    c.measure = std::atoi(read(ini, "measure", "0").c_str()) != 0;
    c.saveTiming = c.measure || std::atoi(readHidden(ini, "save_timing", "0").c_str()) != 0;
    c.modifiersFast = std::atoi(read(ini, "modifiers_fast", "1").c_str()) != 0;
    c.tickVerify = std::atoi(readHidden(ini, "tick_verify", "0").c_str()) != 0;
    c.knowledgeIndex = std::atoi(read(ini, "knowledge_index", "1").c_str()) != 0;
    c.tradeRangeCache = std::atoi(read(ini, "trade_range_cache", "1").c_str()) != 0;
    c.popsPacing = std::atoi(read(ini, "pops_pacing", "1").c_str()) != 0;
    c.parforPool = std::atoi(read(ini, "parfor_pool", "1").c_str()) != 0;
    return c;
}

} // namespace perf
