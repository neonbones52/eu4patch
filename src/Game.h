#pragma once
// eu4.exe 1.37.5: addresses, field offsets and the few helpers every module needs to touch the game.
// Confidence: A = checked in the assembly, B = Ghidra decompilation (of the GOG build, with its eu4.pdb).
#include <cstdint>

namespace perf::game {

namespace addr {

// Addresses are absolute for image base 0x140000000 and rebased with rva(). The uint64_t variables below differ
// between builds: code and data addresses, and two idler field offsets; 0 until resolveAddresses() finds them by their
// byte signatures (SigTable.inc, made by tools/make_sigs.py; the GOG and Steam builds' values are there). The uint32_t
// constants are field and vtable offsets that are the same in the GOG and Steam builds (checked 2026-12-05 in the
// aligned instructions of both; the GOG build is the later release_1.37.5-gog-fix branch, Steam release_1.37.5).
inline constexpr uint64_t kImageBase = 0x140000000;
inline constexpr uint32_t kGogTimeDateStamp = 0x6915E11F;   // the build the signatures were made from
inline constexpr uint32_t kGogSizeOfImage = 0x25C3000;
inline constexpr uint32_t kSteamTimeDateStamp = 0x66FE6AB9; // the build they were checked against
inline constexpr uint32_t kSteamSizeOfImage = 0x25E0000;

inline uint64_t CurrentGameState_pInstance = 0;   // CCurrentGameState* (a CGameState)

// CGameState
inline constexpr uint32_t GS_CurrentDate = 0x1DD0;           // int: hours since 1.1.-5000, 365-day years
inline constexpr uint32_t GS_vTick = 0x1DF8;                 // float, compared with seconds[speed], zeroed when a day
                                                             // is queued (A: 0x140756CDC, 0x140756E43); 0x1DFC is
                                                             // _vCampaignTick, which only grows
inline constexpr uint32_t GS_pGraphicsOwner = 0x1E00;        // CEU3Idler* (A: RenderFrameIfNeeded)
inline constexpr uint32_t GS_nGameSpeed = 0x1E08;            // int, 0..4 = speeds 1..5 (A)
inline constexpr uint32_t GS_pSaveGameLoader = 0x74C8;       // CCurrentGameState: CSaveGameLoader*, set only inside
                                                             // CCurrentGameState::Load (A: 0x14074AAC8 / 0x14074AC03)
inline uint64_t GameState_HandleDailyTick = 0;   // (this): one game day
inline uint64_t GameState_DailyUpdate = 0;       // (this)
inline uint64_t GameState_DailyUpdateSerialCountry = 0;
inline uint64_t GameState_DailyUpdateAI = 0;
inline uint64_t GameState_DailyUpdateProvinces = 0;
inline uint64_t GameState_MonthlyUpdate = 0;     // (this, bool)
inline uint64_t GameState_Tick = 0;              // (this, float dt in XMM1) (A): queues at most one
                                                                     // CDailyTickCommand per call

// Frame: CInGameIdler::Idle(this, bool run) runs CEU4Application::Update (executes queued commands, among them the day
// queued by the previous frame), the GUI views, autosave, then Tick if !CGameSpeed::IsActuallyPaused, the map, Render.
inline uint64_t InGameIdler_Idle = 0;
// The idler classes have store-specific fields, so these two offsets differ: GOG 0x408 / 0x328, Steam 0x418 / 0x330.
inline uint64_t Idler_pGameSpeed = 0;     // CGameSpeed* (A: read before every IsActuallyPaused call in Idle)
inline uint64_t Idler_pApplication = 0;   // CEU3Idler::_Super, CEU4Application* (A: RenderFrameIfNeeded)
inline uint64_t EU4Application_Update = 0;       // (this): CSession::Update etc.
inline constexpr uint32_t App_pSession = 0x370;              // CSession* (A)
inline constexpr uint32_t Session_pServer = 0x58;            // CServer* (A)
inline constexpr uint32_t ServerVt_Send = 0x40;              // void (CServer*, bool): hands posted commands on to the
                                                             // session, as RenderFrameIfNeeded does (A: call site)
inline uint64_t GameSpeed_IsActuallyPaused = 0;  // bool (CGameSpeed*)
inline uint64_t EU3Idler_IsMultiplayerWithPlayers = 0;  // bool (CEU3Idler*)
inline uint64_t Application_UpdateOneFrame = 0;  // (this, bool); frames inside a day nest. Found through the call in
                                                 // RenderFrameIfNeeded: its start differs on Steam (measure only)

// gGameSpeedRenderInterval: float[5], seconds between frames drawn inside a day by RenderFrameIfNeeded, multiplied by
// CSettings+0x284 (1.0). Read only by RenderFrameIfNeeded (A: the one displacement in .text). 0.02 x4, 0.05.
inline uint64_t RenderIntervalTable = 0;

// CCountry
inline uint64_t Country_DailyUpdateSerial = 0;   // (this)
inline uint64_t Country_CalculateModifier = 0;   // (this, const char* fileline, bool) (A)
inline uint64_t Country_SetArmyTradition = 0;    // (this, const CFixedPoint*) (B)
inline uint64_t Country_SetNavyTradition = 0;
inline uint64_t Str_SetArmyTraditionFileline = 0;   // "...\\country.cpp:29220"
inline uint64_t Str_SetNavyTraditionFileline = 0;   // "...\\country.cpp:29232"
inline constexpr uint32_t C_pNeedsRefreshFileline = 0x2858;  // const char*: who raised _bNeedsRefresh
inline constexpr uint32_t C_bNeedsRefresh = 0x2882;
// (this): clears CDiplomacyStatus::_bHasChanged in all statuses of the country; real work only while a save loads (A)
inline uint64_t Country_CheckDiplomacyChange = 0;
inline constexpr uint32_t C_Tag = 0x20;                      // CCountryTag, 8 bytes; _nIndex = bits 32..47 (A)
inline constexpr uint32_t C_nOwnedProvinces = 0x1344;        // int: _OwnedProvinces._Array._nSize (A: UpdateEstates)
inline constexpr uint32_t C_TagType = 0x26;                  // char: _Tag._Type; 7 = skipped by the game (A)

// Estates. UpdateEstates(this, bool monthlyDay, bool) checks every estate type's script condition for the country and
// adds/removes estates; monthlyDay is the country's own day of the month (_Tag._nIndex % month length) (B).
inline uint64_t Country_UpdateEstates = 0;
inline uint64_t Ret_DailyUpdateSerial_UpdateEstates = 0;   // after the call at 0x1402EF51B (A)
inline uint64_t EstateType_IsValidForCountry = 0;   // bool (type, CCountryTag by value, CString*) (A)
inline uint64_t Country_HasEstate = 0;           // bool (this, const CEstateType*) (A)

// Monthly: CGameState::MonthlyUpdate calls MonthlyUpdateSerial(country, bool, true) for all ~1360 _AllCountries,
// dead tags included; the parallel monthly loops go over _ActiveCountries only (B).
inline uint64_t Country_MonthlyUpdateSerial = 0;
inline uint64_t Ret_MonthlyUpdate_CountrySerial = 0;   // after the call at 0x14075CF03 (A)

// The daily serial country loop (A): DailyUpdateSerialCountry goes over _ActiveCountries (CPdxArray: data, int size).
inline constexpr uint32_t GS_ActiveCountries_pData = 0x1D08;
inline constexpr uint32_t GS_ActiveCountries_nSize = 0x1D14;
inline uint64_t Ret_DailyUpdateSerialCountry_Country = 0;   // after the call at 0x14075A3CB (A)
inline constexpr uint32_t kCountrySize = 39800;              // sizeof(CCountry) (Ghidra layout)

} // namespace addr

struct Ymd {
    int year, month, day;
};
Ymd toYmd(int32_t date);      // game date (hours since 1.1.-5000, 365-day years) to calendar

void init();                  // records the module base (cheap, safe in DllMain)
uint32_t imageTimeDateStamp();   // of the running exe, for the log
uint32_t imageSize();
// The builds the signatures were made from (GOG) and checked against (Steam); any other is found by signatures alone.
enum class Build { Other, Gog, Steam };
Build knownBuild();
const char* buildName(Build b);
// Finds every build-dependent address by its signature (Sig.cpp). All or nothing: true only when each signature
// matched exactly once and each call site calls the function it should; logs what did not fit.
bool resolveAddresses(bool logFailures);
uintptr_t base();
void* rva(uint64_t absolute);

template <class T>
T& field(void* obj, uint64_t offset) {
    return *reinterpret_cast<T*>(static_cast<uint8_t*>(obj) + offset);
}

void* gameState();            // CCurrentGameState::_pInstance, null outside a game
int32_t currentDate();        // 0 outside a game
// For patches that change what the game computes: true when such a patch must leave the game alone (no game, a save
// is loading, no graphics owner yet, or multiplayer with other players).
bool keepVanilla();

} // namespace perf::game
