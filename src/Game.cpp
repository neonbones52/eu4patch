#include "Game.h"

#include <windows.h>

namespace perf::game {
namespace {

uintptr_t g_base = 0;

const IMAGE_NT_HEADERS64* ntHeaders() {
    const auto exe = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    return reinterpret_cast<const IMAGE_NT_HEADERS64*>(exe + dos->e_lfanew);
}

} // namespace

void init() { g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }

uint32_t imageTimeDateStamp() { return ntHeaders()->FileHeader.TimeDateStamp; }
uint32_t imageSize() { return ntHeaders()->OptionalHeader.SizeOfImage; }
Build knownBuild() {
    const uint32_t stamp = imageTimeDateStamp(), size = imageSize();
    if (stamp == addr::kGogTimeDateStamp && size == addr::kGogSizeOfImage) return Build::Gog;
    if (stamp == addr::kSteamTimeDateStamp && size == addr::kSteamSizeOfImage) return Build::Steam;
    return Build::Other;
}

const char* buildName(Build b) { return b == Build::Gog ? "GOG" : b == Build::Steam ? "Steam" : "unknown"; }

uintptr_t base() { return g_base; }

void* rva(uint64_t absolute) { return reinterpret_cast<void*>(g_base + (absolute - addr::kImageBase)); }

void* gameState() { return *static_cast<void* const*>(rva(addr::CurrentGameState_pInstance)); }

Ymd toYmd(int32_t date) {
    static constexpr int kMonthDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int64_t days = (static_cast<int64_t>(date) - 43800000) / 24;
    int64_t year = days / 365, doy = days % 365;
    if (doy < 0) doy += 365, --year;
    int m = 0;
    while (doy >= kMonthDays[m]) doy -= kMonthDays[m++];
    return {static_cast<int>(year), m + 1, static_cast<int>(doy) + 1};
}

int32_t currentDate() {
    void* gs = gameState();
    return gs ? field<int32_t>(gs, addr::GS_CurrentDate) : 0;
}

bool keepVanilla() {
    void* gs = gameState();
    if (!gs || field<void*>(gs, addr::GS_pSaveGameLoader)) return true;
    void* owner = field<void*>(gs, addr::GS_pGraphicsOwner);
    if (!owner) return true;
    return reinterpret_cast<bool (*)(void*)>(rva(addr::EU3Idler_IsMultiplayerWithPlayers))(owner);
}

bool isAI(uint64_t tag) {
    void* gs = gameState();
    const auto* first = field<const int32_t*>(gs, addr::GS_Controllers);
    const auto* last = field<const int32_t*>(gs, addr::GS_Controllers + 8);
    return first != last && first[static_cast<int16_t>(tag >> 32)] == 0;
}

} // namespace perf::game
