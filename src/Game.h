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
// monthly_spread (patches/MonthlySpread.cpp), A: the assembly of CGameState::MonthlyUpdate (docs/PATCHES.md).
inline constexpr uint32_t GS_UsedProvinces = 0x1CD0;     // CPdxArray<CProvince*>: vtable, data +8, capacity, size +0x14
inline constexpr uint32_t GS_AllCountries = 0x1CE8;      // CArray<CCountry*>: first, last; entry 0 is "---"
inline constexpr uint32_t GS_ActiveCountries = 0x1D00;   // CPdxArray<CCountry*>
inline constexpr uint32_t GS_Controllers = 0x1D48;       // std::vector<int> by country index, 0 = AI (IsControllerAI)
inline constexpr uint32_t GS_StartDate = 0x1DF4;         // the date InitializeNewGame starts from; in the save (B)
inline constexpr uint32_t P_Id = 0x20;                   // CProvince
inline constexpr uint32_t P_Owner = 0x468;               // CCountryTag; the top byte 0 = nobody
// The game's ParallelFor3 instances, void (CPdxArray*, functor*): they read the array's data and size only.
inline uint64_t Par_ProvinceMonthly = 0;       // CProvince::MonthlyUpdateOnlyChangeSafePrivateAndCache
inline uint64_t Par_CountryMonthly = 0;        // CCountry::MonthlyUpdateOnlyChangeSafePrivateAndCache; its functor holds
                                               // int** : 1000 random numbers, each country reads two by its own index
inline uint64_t Par_CountryFavors = 0;         // CCountry::UpdateFavors
inline uint64_t Par_CountryPowerBalance = 0;   // CAIStrategy::RecalcPowerBalanceThreatSafePrivateAndCache
inline uint64_t Province_MonthlyUpdateSerial = 0;   // void (CProvince*), called by MonthlyUpdate only
inline uint64_t Random_GetIntegersForMacro = 0;     // void (const char* file, int line, int* out): 1000 numbers
// province_modifiers_parallel (patches/ProvinceParallel.cpp, GOG), A: the assembly of CProvince::MonthlyUpdateSerial (after
// the prologue; mov rcx, r13 of the CalculateModifier call; after the call) and of CalcGreatProjectModifiers 0x14095D220
inline uint64_t MPS_Start = 0, MPS_Modifiers = 0, MPS_AfterModifiers = 0;
inline uint64_t GreatProject_UpdateCachedData = 0;   // void (CGreatProject*)
// country_modifiers_parallel (patches/CountryParallel.cpp, GOG), A: the assembly of CCountry::MonthlyUpdateSerial (after the
// prologue; mov rcx, r12 of the CalculateModifier call; after the call; the epilogue)
inline uint64_t MUC_Start = 0, MUC_Modifiers = 0, MUC_AfterModifiers = 0, MUC_Epilogue = 0;
// army_pass_parallel (patches/ArmyPass.cpp, GOG), A: the assembly of CArmy::DailyUpdate, CGameState::DailyUpdate and
// CAIThreatEvaluation::UpdateArmy
inline uint64_t ADU_Attrition = 0, ADU_Epilogue = 0;     // CArmy::DailyUpdate: before the attrition; the epilogue
inline constexpr uint32_t kArmyDailyUpdateToAttrition = 0x124;   // from the function to ADU_Attrition
inline uint64_t DU_CountriesDone = 0;                    // CGameState::DailyUpdate: after DailyUpdateSerialCountry
inline uint64_t TE_Entry = 0, TE_EntryDone = 0;          // UpdateArmy: an entry goes into a province's vector; after it
inline uint64_t Army_GetAttritionLevel = 0;              // int* (this, int* out, CString*, CString*, CProvince*, int)
inline uint64_t TE_UpdateArmy = 0;                       // (CAIThreatEvaluation*, const CArmy*)
inline uint64_t TE_VersionEmplace = 0;                   // {node*, bool added}* (table, out, const CID*)
inline uint64_t TE_EntryGrow = 0;                        // std::vector::_Emplace_reallocate(this, where, const T&), 16 B
inline uint64_t TE_Instance = 0;                         // CAIThreatEvaluation, the object itself
inline uint64_t Date_GetYear = 0, Date_GetDayOfYear = 0; // int (const CGregorianDate*)
inline constexpr uint32_t GS_pProvinces = 0x1CA8;        // CProvince[], by id
inline constexpr uint32_t GS_pGreatProjects = 0x25B0;    // CGreatProjectManager*: CPdxArray<CGreatProject> at +0x50
inline constexpr uint32_t GPM_pProjects = 0x58, GPM_nProjects = 0x64;
inline constexpr uint32_t GP_ProvinceId = 0x5E0;         // int, 0 = not in the game (ExistsInGame)
inline constexpr uint32_t kGreatProjectSize = 0x5E8, kProvinceSize = 0x2E10;
inline constexpr uint32_t P_Template = 0x28, Template_pArea = 0x40, Area_pRegion = 0x18;
inline constexpr uint32_t CDB_pCountries = 0x118;        // CCountryDataBase: CCountry*[], by tag index

// The daily serial country loop (A): DailyUpdateSerialCountry goes over _ActiveCountries (CPdxArray: data, int size).
inline constexpr uint32_t GS_ActiveCountries_pData = 0x1D08;
inline constexpr uint32_t GS_ActiveCountries_nSize = 0x1D14;
inline uint64_t Ret_DailyUpdateSerialCountry_Country = 0;   // after the call at 0x14075A3CB (A)
inline constexpr uint32_t kCountrySize = 39800;              // sizeof(CCountry) (Ghidra layout)

// Start-up (patches/Startup.cpp, docs/PATCHES.md).
// Music assets (patches/StartupMusic.cpp), A: AudioMusicCreate's code around the call.
inline uint64_t LoadAssetsAudio = 0;           // NAssetFactoryAudio::LoadAssetsAudio, main thread, before loading
inline uint64_t AudioMusicOpen = 0;            // OggVorbis_File* (SMusicDesc*, bool inMemory)
inline uint64_t Ret_AudioMusicCreate_Open = 0; // after AudioMusicCreate's call of AudioMusicOpen(desc, true)
inline uint64_t Ogg_Clear = 0;                 // int ov_clear(OggVorbis_File*)
inline uint64_t Operator_DeleteSized = 0;      // void operator delete(void*, size_t)
inline uint64_t EU4Application_InitEU4 = 0;         // (this): the loading thread's work; returns when loading is done
inline uint64_t TriggerOptimizer_GetProfileGuidedRank = 0;   // uint64 (this, CTrigger*) (A; patches/StartupTriggers.cpp)
inline uint64_t EU4Application_LoadDatabases = 0;   // (this): the ~60 databases, on the loading thread (B)
inline uint64_t Version_SetupFromManifestFile = 0;  // (CVersion*, const CString* manifest): opens and hashes every
                                                    // file of checksum_manifest.txt; CCreateChecksumTask, a worker (A)
inline uint64_t PdxTraceCallStack = 0;              // (CString* out, int skip, int depth) (A: call site)
inline uint64_t Ret_CalculateNeighborPaths_TraceCallStack = 0;   // after the call at 0x140A4058E; the result is
                                                                 // only logged (A)
// The anonymous CModifierPictureVerifierTask::operator()(this): a worker drains a queue of CGraphicalModifier* that the
// loading thread fills and logs the ones whose pictures do not exist (A: 0x1408D7300).
inline uint64_t ModifierPictureVerifierTask_Run = 0;
inline constexpr uint32_t PVTask_pData = 0x0;      // CVerifierData* (A)
inline constexpr uint32_t PVData_pMutex = 0x0;     // _Mtx_t of _AccessMutex (A)
inline constexpr uint32_t PVData_pQueue = 0x10;    // CGraphicalModifier**: _ModifiersToCheck data (A)
inline constexpr uint32_t PVData_nQueue = 0x1C;    // int: its size; the task pops from the end (A)
inline constexpr uint32_t PVData_bCanQuit = 0xA8;  // bool: set when loading is done; the task ends once it sees it with
                                                   // an empty queue (A)
// Scripted effect/trigger templates (patches/StartupMeta.cpp). Both (this, CString* source in/out, args[, params]);
// they walk the placeholders backwards and rebuild the whole source for each (B; layout A).
inline uint64_t MetaScript_ProcessSourceForArguments = 0;   // $arg$: CPdxArray<SArgumentData> (0x28: name, start, end)
inline uint64_t MetaScript_ProcessSourceForMacros = 0;      // [[arg]...]: this->_Macros, SMacroData 0x50 at +0x78/+0x84
inline uint64_t StdString_Assign = 0;   // std::string& std::string::assign(const char*, size_t), the game's (A: call)
// PhysFS (win32 platform layer; patches/StartupVfs.cpp), B: decompilation, the GOG build's names.
inline uint64_t Physfs_PlatformStat = 0;     // int (const char* utf8, PHYSFS_Stat*, int follow): GetFileAttributesExW
inline uint64_t Physfs_DoOpen = 0;           // HANDLE (const char* utf8, DWORD access, DWORD creation): CreateFileW,
                                             // INVALID_HANDLE_VALUE on failure; platformOpenRead/Write/Append call it
inline uint64_t Physfs_PlatformDelete = 0;   // int (const char* utf8)
inline uint64_t Physfs_PlatformMkDir = 0;    // int (const char* utf8)
inline uint64_t Physfs_FileTimeToUnix = 0;   // int64 (const FILETIME*): local time zone + _mktime64; -1 and the error
                                             // code on failure
inline uint64_t Physfs_ZipRead = 0;          // int64 ZIP_read(PHYSFS_Io*, void* buf, uint64 len) (patches/StartupZip.cpp)
inline uint64_t Physfs_SetErrorCode = 0;     // void PHYSFS_setErrorCode(int)
inline uint64_t Physfs_WinErrMap = 0;        // int (DWORD win32 error): PHYSFS_ErrorCode, 0 = none
inline uint64_t Mtx_lock = 0;     // int _Mtx_lock(_Mtx_t), the static CRT's (Ghidra name)
inline uint64_t Mtx_unlock = 0;   // int _Mtx_unlock(_Mtx_t)

// Saves (docs/PATCHES.md), B: decompilation. An autosave: CInGameIdler -> HandleAutosave -> SaveHelper_Autosave ->
// (ironman) HandleIronmanSave -> HandleLocalIronmanSave -> SaveHelper_Save -> DoLocalIronmanSave -> GameState_Save ->
// CSaveGameWriter::RunSaveGameTask -> GameStateSaveTask_Run, all on the main thread: SaveToSaveGame three times
// (gamestate, meta, ai) into memory files, a CZipArchive in memory (AddFile / WriteDeflateCompressed, zlib 1.2.3
// level 3), then the archive is written to the .tmp file; DoLocalIronmanSave then backs up the old save and renames.
inline uint64_t SaveHelper_Autosave = 0;          // void ()
inline uint64_t SaveHelper_Save = 0;              // ESaveStatusEnum (SSaveGameParameters*)
inline uint64_t Save_MoveLocalSaveToBackup = 0;   // bool (SSaveGameParameters*)
inline uint64_t GameState_Save = 0;               // bool (CCurrentGameState*, CFile*, bool, bool, bool, bool)
inline uint64_t GameStateSaveTask_Run = 0;        // void (CGameStateSaveTask*)
inline uint64_t SaveGame_SaveToSaveGame = 0;      // bool (CFile*, CPersistent*, const char*, uint64)
inline uint64_t Zip_AddFile = 0;                  // bool (CZipArchive*, CFile*, CString*, int method, int level)
inline uint64_t Zip_WriteDeflateCompressed = 0;   // int (CZipArchive*, CFile* src, uint8* scratch, uint64 scratchSize,
                                                  //      uint32* crc, int level): compressed bytes, 0 on failure
inline uint64_t Zip_ExtractFile = 0;              // bool (CZipArchive*, CFile* out, CString* name)
inline uint64_t GameSetup_LoadFile = 0;           // bool NGameSetup::LoadFile(CEU4Application*, CSession*, const char*
                                                  // path, CBlob*, bool): reads the save, inflates "gamestate" by
                                                  // CZipArchive::ExtractFileThreaded (ExtractFile in a TBB task while
                                                  // this thread keeps the session going), then CCurrentGameState::Load
// CZipArchive (A: ExtractFile): CFile* _pFile +0x00, SZipArchiveCentralDirectoryHeader** headers +0x10 (a vector),
// uint16 entry count +0x32 (_DirectoryEnd.nNumTotalEntries). The header: the central directory record as in the file
// from +0x00 (flags +0x08, method +0x0A, CRC +0x10, sizes +0x14/+0x18, name length +0x1C, local header offset +0x2A),
// char* name +0x30.
inline uint64_t GameState_LoadLoader = 0;         // bool (CCurrentGameState*, CSaveGameLoader*): every load of a save
                                                  // (menu, console, and "Continue", which goes through the session's LoadFile)
inline uint64_t SaveGameLoader_UnzipFile = 0;     // bool (CFile* zip, CMemoryFile* out, CString* name)
// Serialisation (patches/SaveWriter.cpp), A: the assembly of the functions named.
inline uint64_t Writer_WriteUniformShorts = 0;   // void CWriter::WriteUniformWithSpace<CArray<short>>(CWriter*, int label,
                                                 //      CArray<short>*): label, start list, indent, per element
                                                 //      sprintf("%d") into a CToken 0xC + CWriter::Write, new line, end list
inline uint64_t Writer_WriteFixed = 0;           // void CWriter::Write(CWriter*, const CFixedPoint*): snprintf
                                                 //      "%d.%03d" of value/1000, value%1000 into a CToken 0xD, then
                                                 //      CWriter::Write; 217 call sites (A)
inline uint64_t Writer_WriteLabel = 0;           // void (CWriter*, int)
inline uint64_t Writer_WriteStartList = 0;       // void (CWriter*), and the three below
inline uint64_t Writer_WriteIndent = 0;
inline uint64_t Writer_WriteNewLine = 0;
inline uint64_t Writer_WriteEndList = 0;
inline uint64_t MemoryFile_Ctor = 0;   // CMemoryFile* (this, uchar* buf, int capacity, CBlob* overflow, EFileType,
                                       //               EFileMode, bool deleteBuffer, bool deleteBlob) (B)
inline uint64_t MemoryFile_Dtor = 0;   // void (this)
inline uint64_t Lexer_nBase = 0;        // int CLexer::_nBase: CWriter::Write writes a token t with _nBase < t <
inline uint64_t Lexer_nUsedLookup = 0;  // int CLexer::_nUsedLookupIndicies   _nUsedLookupIndicies as a lookup string
// CWriter (A: SaveToSaveGame builds one on its stack): vtable +0x00, int _Level +0x08, CFile* _pFile +0x10,
// bool _bFileIsBinary +0x18, bool _bDeleteFile +0x19; 0x20 bytes. CFile: EFileType _Type +0x10 (BINARY_FILE = 0).
inline constexpr uint32_t Writer_pFile = 0x10;
inline constexpr uint32_t Writer_bBinary = 0x18;
inline constexpr uint32_t kWriterSize = 0x20;
inline constexpr uint32_t FileVt_Length = 0x88;   // CFile vtable: int (this), the file's length (A: WriteDeflateCompressed)

// Tick (docs/PATCHES.md): patches/Modifiers.cpp and knowledge_index. B: decompilation of the GOG build; the
// Steam functions are the same instruction for instruction (checked 2026-12-06).
inline uint64_t Country_RefreshKnowledge = 0;         // void (this, const char* fileline): rebuilds what the country
                                                      // knows (neighbours, allies, spy networks, ...)
inline uint64_t Country_UpdateOpinionCachePair = 0;   // void (this, CCountryTag by value, bool): one entry
inline uint64_t Country_UpdateOpinionCacheAll = 0;    // void (this, bool): the whole row
inline uint64_t CB_UpdateIfNeeded = 0;      // bool CCountryCasusBellis::UpdateCasusBellisIfNeeded(this, fileline)
inline uint64_t Country_CalculateArmyPower = 0;       // fixed_point CCountryCachedData:: (this, bool)
inline uint64_t Country_CalculateMilitaryPower = 0;   // the same
// army_power_weekly (patches/ArmyPower.cpp, GOG): the block of the three powers in DailyUpdateSerial and what follows it
inline uint64_t DUS_Power = 0, DUS_PowerDone = 0;

inline uint64_t Diplomacy_Clear = 0;   // void CDiplomacy::Clear(this): when a session ends
inline uint64_t Modifier_AddAssign = 0;     // CModifier& CModifier::operator+=(this, const CModifier&) (A)
inline uint64_t Modifier_GetValue = 0;      // int* CModifier::GetValue(this, int* out, ModifierType) (A)
inline uint64_t Operator_NewArray = 0;      // void* operator new[](size_t), the game's (A: operator+= grows with it)
inline uint64_t CountryCachedData_GetModifiers = 0;   // CCountryModifiers* (this): tbb ETS lookup, then
                                                      // _Modifiers unless it is being calculated elsewhere (A)
inline uint64_t CountryDataBase_pInstance = 0;        // CCountryDataBase* (A: found in UpdateTrust's first load)
inline constexpr uint32_t CCD_Modifiers = 0x8;            // CCountryModifiers: EState _State +0 (1 = CALCULATING, A),
                                                          // CModifier Modifier +8 (the country's total)
// CModifier (192 B, A: operator+= / GetValue / AddValue): bool _bDense +0x10; CArray<const CModifier*> _Added +0x38
// (first, last +0x40, end +0x48); _Elements (CPdxHybridArray<SModifierElement {int id; int value;}, 8, int>) +0x50:
// data +0x58, capacity +0x60, size +0x64. A dense modifier keeps the element of type t at index t for t < 0x286.
inline constexpr uint32_t Mod_bDense = 0x10;
inline constexpr uint32_t Mod_AddedLast = 0x40;
inline constexpr uint32_t Mod_AddedEnd = 0x48;
inline constexpr uint32_t Mod_pData = 0x58;
inline constexpr uint32_t Mod_nCapacity = 0x60;
inline constexpr uint32_t Mod_nSize = 0x64;
inline constexpr int32_t kModNone = 0x286;                // _MODIFIER_NONE_: skipped by operator+=

// knowledge_index (third_party/bellows/src/modules/knowledge_index.cpp, docs/PATCHES.md)
// (SigTable.inc: 0 on other builds). A: the bytes are the ones Bellows pinned by SHA-256 in its symbols.toml; names
// from the pdb.
inline uint64_t Country_CalculateIsFriend = 0;   // bool (this, CCountry* other, CCountryTag by value, CString*)
inline uint64_t Country_GetTopOverlord = 0;      // CCountryTag* (this, CCountryTag* result, bool): hidden result (A)
inline uint64_t Province_IsOverseas = 0;         // bool (this, CProvince* other, bool)
inline uint64_t Province_IsAdjacentToEmpireProvince = 0;   // bool (this, CCountryTag by value)
inline uint64_t Papacy_AccessInstanceData = 0;   // CPapacyInstanceData* (CPapacy*)
inline uint64_t Province_SetCulture = 0;         // void (this, CCulture*, bool, bool)
inline uint64_t Province_SetOwner = 0;           // void (this, SSetOwnerParameters*)
inline uint64_t GameState_ChangeTags = 0;        // void (CGameState*, CCountryTag*, CCountryTag*)
inline uint64_t InGameIdler_InitGameData = 0;    // void (CInGameIdler*): after every load and for a new game
// Instructions inside RefreshKnowledge (A: docs/PATCHES.md): the loop's head, a pair's body, the walk over C's provinces,
// the walk's end (writes the row's +0x45 from r15b, cl, r8b, r9b), after the loop.
inline uint64_t RK_LoopHead = 0, RK_Pair = 0, RK_Walk = 0, RK_WalkEnd = 0, RK_PairsDone = 0;
inline uint64_t RebelIndex = 0, PirateIndex = 0, NativesIndex = 0;   // int: country indexes the loop's filter skips
inline uint64_t Map_pInstance = 0;               // CMap*
// modifiers_fast, its GetValue part (patches/Modifiers.cpp). CModifier::GetValue (A: 0x1408E5E00) ends with
// obj = *(defs + id * 96 + 0x40); obj ? obj->vtable[1](obj, out, this, &value) : *out = value.
inline uint64_t ModifierDefs_pData = 0;          // the address of the definitions table pointer
inline constexpr uint32_t kModDefSize = 96, ModDef_pValueObject = 0x40;
// CCountry::GetTolerance(this, out, CProvince*, CReligion*) (A: 0x1402FFC10) copies the province's modifier
// (province + 0x998) into a sparse CModifier on its stack (without the 0x286 placeholders, with its string, the vector of
// sources and their reference counts) and calls GetTolerance(this, out, CModifier* copy, CReligion*) (A: 0x140300360),
// which hands the copy only to GetToleranceOfGroup (A: 0x1403006D0): it reads +0x10 (dense), +0x58 (pairs), +0x64
// (count) for the first pair of type 0x266 (heretic) or 0x267 (heathen), and gives the copy to that type's value object.
inline uint64_t Country_GetToleranceInProvince = 0, Country_GetToleranceWithModifier = 0;
inline constexpr uint32_t P_Modifier = 0x998;
inline constexpr int32_t kModTolHeretic = 0x266, kModTolHeathen = 0x267;
// Army searches (patches/ArmySearch.cpp), A: their assembly. GetAnyModifierBoolean(unit, type, bool, CString*)
// ORs the type from the leader, the unit's own modifier, its regiments (a modifier built for the call) and the country's
// cached modifiers, through a callback each sub-unit; its CString* is stored and never read. GetAnyModifierValue(unit,
// out, type, bool, CString* tooltip) sums the same (GetLeaderModifierValue sets *out first) and appends to the tooltip
// when one is given. Both only read.
inline uint64_t Unit_GetAnyModifierBoolean = 0, Unit_GetAnyModifierValue = 0;
inline uint64_t ArmyTargetSearch_FindNextTarget = 0, PathFind_Find = 0, NeighborFinder_FindValidNeighbors = 0;
// CArmy::HaveAccess(this, province, bool log, bool, bool, CCountryTag, CString* tooltip, bool, CCountryFlagCache<char>*)
// (B: decompilation; 0x1401A22B0): the province's owner IsPrimitive (all DLCs, religion, reforms), land/sea and a
// loadable navy, impassable, terra incognita, exile; then CUnit::HaveAccess -> HasAccessOnBehalfOfCountry ->
// CCountry::HaveAccess, whose country-pair part (HasConditionalAccess) the game itself keeps in the flag cache. Reads only
// (the random log, when on, only writes log lines).
inline uint64_t Army_HaveAccess = 0;
// trade_range_cache (patches/TradeRange.cpp): bool CCountry::IsInTradeRange(this, CProvince*, const CFixedPoint*
// threshold) (A: 0x140351FA0; the CFixedPoint comes by address).
inline uint64_t Country_IsInTradeRange = 0;
// modifiers_fast, trade nodes (patches/TradeDownstream.cpp): bool CTradeNode::FindNodeDownStream(unused,
// CTradeNode* a, CTradeNode* b, CTradeManager*) (A: 0x140B5A570): b is a, or lies downstream of a (depth-first walk of
// the outgoing links, no visited set).
inline uint64_t TradeNode_FindNodeDownStream = 0;
// modifiers_fast, fleet cannons (patches/Cannons.cpp), A: GetTotalNumOfCannons' assembly (GOG 0x140D52DB0).
inline uint64_t Unit_GetTotalNumOfCannons = 0;             // int (CUnit*)
inline uint64_t SubUnit_GetDrillModifier = 0;              // CModifier* (CSubUnit*, CModifier* out): constructs out
inline uint64_t SubUnit_GetRegimentCategoryModifier = 0;   // void (ESpecialUnitCategory, CCountryTag by value, CModifier*)
inline uint64_t MercenaryCompany_GetModifier = 0;          // CModifier* (CMercenaryCompany*)
inline uint64_t Leader_GetPersonality = 0;                 // CLeaderPersonality* (CLeader*): a CModifier at +0
inline uint64_t SubUnit_GetTechCountry = 0;                // CCountryTag* (CSubUnit*, CCountryTag* out)
inline uint64_t Navy_GetFlagship = 0;                      // CSubUnit* (CNavy*): only reads
inline uint64_t Modifier_Dtor = 0;                         // void CModifier::~CModifier(this)
inline uint64_t Navy_vtable = 0;                           // CNavy's vtable (its constructor writes it)
// modifiers_fast, the monthly country x country loops (patches/CountryPairs.cpp), A: MonthlyUpdateSerial's
// assembly (0x1402F3670): the pairs loop's site (lea rcx, [r12+0x1330], after this IsReal), after it, the rows loop's
// start, its site (lea rcx, [r12+0x1510]), the code after it (lea r15, [r12+0x20])
inline uint64_t MUS_PairsLoop = 0, MUS_PairsDone = 0, MUS_RowsStart = 0, MUS_RowsLoop = 0, MUS_RowsDone = 0;
inline uint64_t Diplo_CheckExpirations = 0;     // void CDiplomacyStatus::CheckExpirations(this, bool alive)
inline uint64_t Diplo_CheckCBExpirations = 0;   // void (this)
inline uint64_t Diplo_UpdateTruce = 0, Diplo_UpdateSpyNetwork = 0;   // void (this)
inline uint64_t Diplo_RemoveOpinion = 0;        // void (this, CTimedOpinionModifier*, int)
inline uint64_t DiploView_UpdateDiplomaticInformation = 0;   // void CCountryDiplomacyView::...(this): clears +0x2884
inline uint64_t DefaultDate = 0;                // CEU3Date: the default date (UpdateTruce compares today with it)
inline uint64_t Ret_MUS_CheckExpirations = 0, Ret_MUS_CheckCBExpirations = 0, Ret_MUS_UpdateTruce = 0,
                Ret_MUS_UpdateSpyNetwork = 0;
// modifiers_fast, province modifiers reset in place (patches/ProvinceRebuild.cpp), A: CProvince::CalculateModifier's
// assembly (0x1409F84E0): the constructor's call (mov rdx, rdi; lea rcx, [rsp+0x20]), after the destructor's call
inline uint64_t Province_CalculateModifier = 0;   // void (CProvince*)
inline uint64_t PCM_Rebuild = 0, PCM_AfterDtor = 0;
inline uint64_t ProvinceModifiers_Ctor = 0;        // CProvinceModifiers* (this, CProvince*)
inline uint64_t VecCString_Tidy = 0;               // std::vector<CString>::_Tidy (this)
inline uint64_t VecSharedModifier_Tidy = 0;        // std::vector<std::shared_ptr<CModifier>>::_Tidy (this)
// parfor_pool (patches/ParforPool.cpp). The game's parallel loops (ParallelFor3/5 and a few more): a local
// CPdxWorkSet (behaviour +0x20, 2 = TryStealSpin; shared work data +0x10, null until Start), then
// Start(this, int unused, int start, int count, std::function<void(int, CPdxAtomic32&)>* item,
// std::function<void(bool)>* onEnd) (A: 0x1401798D0) and SpinTryStealWait(this) (A: 0x140179EC0).
inline uint64_t WorkSet_Start = 0, WorkSet_SpinTryStealWait = 0;
// saves, save_wake (patches/SaveWake.cpp): bool UpdateFunc(void* functor) (A: 0x1405C3EF0), the loop body of
// the helper thread that keeps the loading screen alive while the main thread saves, loads, rebuilds its cached data or
// makes a random New World: calls slot 0x40 of [[functor] + 0x58] with 0, then Sleep(50), returns true.
inline uint64_t LoadingScreen_UpdateFunc = 0;
inline uint64_t Ret_WillFortsBlock_AnyModifierBoolean = 0;   // CUnit::WillFortsBlock asks (unit, 0xE0, false) per move
inline uint64_t Ret_MovementSpeed_AnyModifierValue = 0;      // CArmy::GetMovementSpeedInternal asks (unit, 0xFB, false)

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
bool isAI(uint64_t tag);      // CGameState::IsControllerAI (A: 0x14075BCD0): no list of controllers means "not AI"

} // namespace perf::game
