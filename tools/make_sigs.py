"""Builds the byte signatures EU4Perf uses to find its addresses and build-dependent field offsets in eu4.exe 1.37.5.

The game's source differs a little per store (GOG is the later release_1.37.5-gog-fix branch, Steam release_1.37.5,
with store-specific code: an extra call in CApplication::UpdateOneFrame, extra fields in the idler classes). So every
pattern is made from the GOG eu4.exe (whose eu4.pdb src/Game.h was written against) and must fit the Steam eu4.exe too:
match exactly once in each and give there the value in STEAM below (checked by hand: whole functions compared
instruction by instruction, strings and tables byte by byte, field offsets in the aligned instructions).

A pattern is a run of whole instructions with the build-dependent bytes masked (rel32 of calls and jumps, RIP-relative
and image-base displacements; the stack frame: sub/add rsp sizes, the frame pointer's place, [rsp+x]/[rbp+x] offsets of
locals). The window around the instruction of interest grows until it fits both builds, then by up to two instructions
of margin while it still does. It never crosses the end of the function. An instruction whose encoding itself changes
(disp8 -> disp32 when the frame grows past 0x80) is not covered. Writes src/SigTable.inc, which src/Sig.cpp includes.

  python -I tools/make_sigs.py <GOG eu4.exe> <Steam eu4.exe> src/SigTable.inc

Kinds:
  Func  the function's start: pattern from its first instruction.
  Ret   the return address of a call inside a function (how the patches recognise their caller): pattern around the
        call; at run time the call's target must also be the expected callee.
  Rip   a global (pointer, table, string literal) found through an instruction of a known function that addresses it
        RIP-relative: target = end of that instruction + its displacement.
  Rva   the same for an instruction that indexes a static array from the image base ([reg + idx*4 + rva], reg loaded
        with the image base): target = image base + the displacement.
  Call  a function found through a call to it: target = end of the call + its rel32.
  Disp  a field offset that differs between builds, read from an instruction that accesses the field: the
        instruction's 32-bit displacement (masked in the pattern).
  Site  an instruction inside a function (where a patch hooks the middle of it, src/MidHook.cpp): pattern around it.

Optional: the names in OPTIONAL belong to patches that check their addresses themselves. On a build that is neither the
GOG nor the Steam one (Epic Games) such a name may be missing: Sig.cpp leaves it 0, which turns off only its patch. Any
other name missing turns off everything.
"""
import re
import struct
import sys

from capstone import CS_ARCH_X86, CS_MODE_64, CS_GRP_CALL, CS_GRP_JUMP, Cs
from capstone.x86 import (X86_INS_ADD, X86_INS_LEA, X86_INS_SUB, X86_OP_IMM, X86_OP_MEM, X86_OP_REG, X86_REG_RBP,
                          X86_REG_RIP, X86_REG_RSP)

IMAGE_BASE = 0x140000000

FUNCS = [
    ('GameState_HandleDailyTick', 0x1407575F0),
    ('GameState_DailyUpdate', 0x14075ADA0),
    ('GameState_DailyUpdateSerialCountry', 0x14075A290),
    ('GameState_DailyUpdateAI', 0x14075A670),
    ('GameState_DailyUpdateProvinces', 0x14075A490),
    ('GameState_MonthlyUpdate', 0x14075C850),
    ('GameState_Tick', 0x140756C90),
    ('InGameIdler_Idle', 0x140812B20),
    ('EU4Application_Update', 0x14020F7D0),
    ('GameSpeed_IsActuallyPaused', 0x1407DF520),
    ('EU3Idler_IsMultiplayerWithPlayers', 0x1406EA3D0),
    ('Country_DailyUpdateSerial', 0x1402EE230),
    ('Country_CalculateModifier', 0x140327D50),
    ('Country_SetArmyTradition', 0x1403570A0),
    ('Country_SetNavyTradition', 0x140357170),
    ('Country_CheckDiplomacyChange', 0x1402EE020),
    ('Country_UpdateEstates', 0x14037C600),
    ('EstateType_IsValidForCountry', 0x1407223F0),
    ('Country_HasEstate', 0x14037BD90),
    ('Country_MonthlyUpdateSerial', 0x1402F3670),
    ('Version_SetupFromManifestFile', 0x141706A70),   # (CVersion*, const CString* manifest): the startup file checksum
    ('EU4Application_LoadDatabases', 0x1402085E0),
    ('PdxTraceCallStack', 0x1414CFC80),
    ('ModifierPictureVerifierTask_Run', 0x1408D7300),   # anonymous CModifierPictureVerifierTask::operator()
    ('MetaScript_ProcessSourceForArguments', 0x140DAFF80),
    ('MetaScript_ProcessSourceForMacros', 0x140DAFB90),
    ('Physfs_PlatformStat', 0x1419EFE50),
    ('Physfs_DoOpen', 0x1419F04C0),   # platformOpenRead/Write/Append call it
    ('Physfs_PlatformDelete', 0x1419EF4E0),
    ('Physfs_PlatformMkDir', 0x1419EFB00),
    ('Physfs_ZipRead', 0x1419F1690),
    ('EU4Application_InitEU4', 0x1402007D0),   # the loading thread's work (LoadingThread calls it)
    ('TriggerOptimizer_GetProfileGuidedRank', 0x140B99C90),
    ('LoadAssetsAudio', 0x1415C0730),
    ('AudioMusicOpen', 0x141693890),   # PhysFS zip.c ZIP_read (no name in the pdb)
    # Saves (docs/PATCHES.md): the chain an ironman autosave runs on the main thread, and loading
    ('SaveHelper_Autosave', 0x1405CB5D0),          # EU4SaveGameHelper::Autosave()
    ('SaveHelper_Save', 0x1405CB8B0),              # EU4SaveGameHelper::Save(SSaveGameParameters*)
    ('Save_MoveLocalSaveToBackup', 0x1405C4C00),   # anonymous MoveLocalSaveToBackup(SSaveGameParameters*)
    ('GameState_Save', 0x14074AC20),               # CCurrentGameState::Save(this, CFile*, bool, bool, bool, bool)
    ('GameStateSaveTask_Run', 0x1405CE0C0),        # CGameStateSaveTask::operator()(this)
    ('SaveGame_SaveToSaveGame', 0x1414DDA70),      # SaveGame::SaveToSaveGame(CFile*, CPersistent*, const char*, u64)
    ('Zip_AddFile', 0x1415328A0),                  # CZipArchive::AddFile(this, CFile*, CString*, method, level)
    ('Zip_WriteDeflateCompressed', 0x141533690),   # CZipArchive::WriteDeflateCompressed(this, CFile*, buf, size, crc*, level)
    ('Zip_ExtractFile', 0x141532BE0),              # CZipArchive::ExtractFile(this, CFile*, CString*)
    ('Writer_WriteFixed', 0x140246B90),            # CWriter::Write(const CFixedPoint*): every fixed-point value of a save
    ('GameSetup_LoadFile', 0x140D83330),           # NGameSetup::LoadFile(app, CSession*, path, CBlob*, bool): "Continue"
    ('GameState_LoadLoader', 0x14074AAA0),         # CCurrentGameState::Load(this, CSaveGameLoader*): every save load
    ('SaveGameLoader_UnzipFile', 0x1405CCBF0),     # CSaveGameLoader::UnzipFile(CFile*, CMemoryFile*, CString*)
    # Tick (docs/PATCHES.md): the modifier patch (patches/Modifiers.cpp), knowledge_index
    ('Country_RefreshKnowledge', 0x14093F060),          # CCountry::RefreshKnowledge(this, const char* fileline)
    ('Country_UpdateOpinionCachePair', 0x14038B210),    # CCountry::UpdateOpinionCache(this, CCountryTag, bool)
    ('Modifier_GetValue', 0x1408E5E00),                 # int* CModifier::GetValue(this, int* out, ModifierType)
    ('CountryCachedData_GetModifiers', 0x14093C980),    # CCountryModifiers* CCountryCachedData::GetModifiers(this)
]
# knowledge_index (third_party/bellows, GOG only): what CCountry::RefreshKnowledge's loop calls and who changes what
# its index is built from. A: the bytes equal the ones Bellows pinned in its plugin/symbols.toml (SHA-256), names from
# the pdb (docs/PATCHES.md).
FUNCS += [
    ('Country_CalculateIsFriend', 0x14035A340),        # bool (this, CCountry* other, CCountryTag by value, CString*)
    ('Country_GetTopOverlord', 0x1403D7AD0),           # CCountryTag* (this, CCountryTag* result, bool)
    ('Province_IsOverseas', 0x1409F9BC0),              # bool (this, CProvince* other, bool)
    ('Province_IsAdjacentToEmpireProvince', 0x140A1C310),   # bool (this, CCountryTag by value)
    ('Papacy_AccessInstanceData', 0x140A46D70),        # CPapacyInstanceData* (CPapacy*)
    ('Province_SetCulture', 0x140A14C40),              # void (this, CCulture*, bool, bool)
    ('Province_SetOwner', 0x1409FF250),                # void (this, SSetOwnerParameters*)
    ('GameState_ChangeTags', 0x140762D30),             # void (CGameState*, CCountryTag*, CCountryTag*)
    ('InGameIdler_InitGameData', 0x140819E80),         # void (CInGameIdler*): after every load and for a new game
]
SITES = [   # name, instruction, function containing it
    ('RK_LoopHead', 0x1409406B0, 0x14093F060),   # mov r12, [rsi]: the head of the loop over _ActiveCountries
    ('RK_Pair', 0x14094075D, 0x14093F060),       # test byte [r13+0x46], 2: a pair's body starts
    ('RK_Walk', 0x140940FF7, 0x14093F060),       # xor r15b, r15b: the walk over C's provinces starts
    ('RK_WalkEnd', 0x140941207, 0x14093F060),    # neg r15b: the walk's four bits are written to the row's +0x45
    ('RK_PairsDone', 0x1409412E1, 0x14093F060),  # after the loop
]
RIPS_GOG = [
    ('RebelIndex', 0x142321724, 0x14093F060),     # int: the country index of the rebels (the loop's filter)
    ('PirateIndex', 0x142321758, 0x14093F060),
    ('NativesIndex', 0x14232175C, 0x14093F060),
    ('Map_pInstance', 0x142323D58, 0x140A1C310),  # CMap* (IsAdjacentToEmpireProvince reads it)
    # modifier_value_fast (patches/Modifiers.cpp): the modifier types' definitions, 96 bytes each, value object at +0x40
    ('ModifierDefs_pData', 0x14233BEF8, 0x1408E5E00),   # as CModifier::GetValue reads it (A)
    ('Navy_vtable', 0x141CB3298, 0x140908820),          # CNavy's vtable, as its constructor writes it (A)
]
# modifiers_fast, GetTolerance without the copy (idea: Bellows' province_modifier_view; A: docs/PATCHES.md)
FUNCS += [
    ('Country_GetToleranceInProvince', 0x1402FFC10),   # CFixedPoint* (this, out, CProvince*, CReligion*): copies +0x998
    ('Country_GetToleranceWithModifier', 0x140300360), # CFixedPoint* (this, out, CModifier* local, CReligion*)
    # modifiers_fast, army searches (idea: Bellows' army_search_memo; A: docs/PATCHES.md)
    ('Unit_GetAnyModifierBoolean', 0x140D3F290),       # bool (CUnit*, ModifierType, bool, CString* unused)
    ('Unit_GetAnyModifierValue', 0x140D3EF40),         # CFixedPoint* (CUnit*, out, ModifierType, bool, CString* tooltip)
    ('ArmyTargetSearch_FindNextTarget', 0x1401022E0),  # the AI's daily target search of an army (12 arguments)
    ('PathFind_Find', 0x14096B750),                    # CPathFind::Find (8 arguments)
    ('NeighborFinder_FindValidNeighbors', 0x140195780),   # CNeighborFinder::FindValidNeighborsAndTravelTime (6)
    ('Country_IsInTradeRange', 0x140351FA0),   # bool (this, CProvince*, const CFixedPoint* threshold): trade_range_cache
    ('Army_HaveAccess', 0x1401A22B0),   # bool CArmy::HaveAccess(this, CProvince*, bool, bool, bool, CCountryTag, CString*,
                                        #                        bool, CCountryFlagCache<char>*)
    # modifiers_fast, trade nodes (idea: Bellows' trade_downstream; A: docs/PATCHES.md)
    ('TradeNode_FindNodeDownStream', 0x140B5A570),   # bool (CTradeNode* unused, CTradeNode* a, CTradeNode* b, CTradeManager*)
    # parfor_pool (idea: Bellows' parfor_pool; A: docs/PATCHES.md)
    ('WorkSet_Start', 0x1401798D0),             # void (CPdxWorkSet*, int unused, int start, int count, function* item,
                                                #       function* onEnd)
    ('WorkSet_SpinTryStealWait', 0x140179EC0),  # void (CPdxWorkSet*)
    # saves, save_wake (idea: Bellows' save_wake; A: docs/PATCHES.md)
    ('LoadingScreen_UpdateFunc', 0x1405C3EF0),  # bool (void* functor): slot 0x40 of [[functor]+0x58] with 0, Sleep(50)
]
# modifiers_fast, fleet cannons (idea: Bellows' cannon_merge; A: docs/PATCHES.md)
FUNCS += [
    ('Unit_GetTotalNumOfCannons', 0x140D52DB0),   # int (CUnit*)
    ('Modifier_Dtor', 0x1400943A0),               # CModifier::~CModifier
]
CANNON_CALLS = [   # what GetTotalNumOfCannons calls (A), found through its calls
    ('SubUnit_GetDrillModifier', 0x140AE5C50, 0x140D52DFA, 0x140D52DB0),
    ('SubUnit_GetRegimentCategoryModifier', 0x140AE6020, 0x140D52E11, 0x140D52DB0),
    ('MercenaryCompany_GetModifier', 0x1408FF2A0, 0x140D52E28, 0x140D52DB0),
    ('Leader_GetPersonality', 0x140865C50, 0x140D52E4F, 0x140D52DB0),
    ('SubUnit_GetTechCountry', 0x140ADDA60, 0x140D52E79, 0x140D52DB0),
    ('Navy_GetFlagship', 0x140912580, 0x140D52ED8, 0x140D52DB0),
]
RETS_GOG = [
    ('Ret_WillFortsBlock_AnyModifierBoolean', 0x140D43A46, 0x140D43A00, 'Unit_GetAnyModifierBoolean'),   # 0xE0
    ('Ret_MovementSpeed_AnyModifierValue', 0x1401A69BD, 0x1401A6830, 'Unit_GetAnyModifierValue'),        # 0xFB
]

# modifiers_fast, the monthly country x country loops (A: docs/PATCHES.md)
SITES += [
    ('MUS_PairsLoop', 0x1402F3EA9, 0x1402F3670),   # lea rcx, [r12+0x1330]: the pairs loop's guard, after this IsReal
    ('MUS_PairsDone', 0x1402F4055, 0x1402F3670),   # xor r14d, r14d: after the pairs loop
    ('MUS_RowsStart', 0x1402F4064, 0x1402F3670),   # mov esi, r14d: the rows loop's start
    ('MUS_RowsLoop', 0x1402F406E, 0x1402F3670),    # lea rcx, [r12+0x1510]
    ('MUS_RowsDone', 0x1402F41C7, 0x1402F3670),    # lea r15, [r12+0x20]: after the rows loop
]
PAIRS_CALLS = [   # the loop bodies' callees, through their calls in MonthlyUpdateSerial
    ('Diplo_CheckExpirations', 0x140A6AEA0, 0x1402F403E, 0x1402F3670),
    ('Diplo_CheckCBExpirations', 0x140A6ACB0, 0x1402F4001, 0x1402F3670),
    ('Diplo_UpdateTruce', 0x140A66570, 0x1402F40B6, 0x1402F3670),
    ('Diplo_UpdateSpyNetwork', 0x140A66510, 0x1402F40CA, 0x1402F3670),
    ('Diplo_RemoveOpinion', 0x140A6EF60, 0x1402F417C, 0x1402F3670),
]
FUNCS += [('DiploView_UpdateDiplomaticInformation', 0x140F00570)]
RIPS_GOG += [('DefaultDate', 0x141FB53C4, 0x140A66570)]   # UpdateTruce: cmp edi, [DefaultDate]
RETS_GOG += [
    ('Ret_MUS_CheckExpirations', 0x1402F4043, 0x1402F3670, 'Diplo_CheckExpirations'),
    ('Ret_MUS_CheckCBExpirations', 0x1402F4006, 0x1402F3670, 'Diplo_CheckCBExpirations'),
    ('Ret_MUS_UpdateTruce', 0x1402F40BB, 0x1402F3670, 'Diplo_UpdateTruce'),
    ('Ret_MUS_UpdateSpyNetwork', 0x1402F40CF, 0x1402F3670, 'Diplo_UpdateSpyNetwork'),
]
# modifiers_fast, province modifiers reset in place (A: docs/PATCHES.md)
FUNCS += [('Province_CalculateModifier', 0x1409F84E0), ('ProvinceModifiers_Ctor', 0x14095B790)]
SITES += [
    ('PCM_Rebuild', 0x1409F8539, 0x1409F84E0),     # mov rdx, rdi; lea rcx, [rsp+0x20]: the constructor's call
    ('PCM_AfterDtor', 0x1409F8561, 0x1409F84E0),   # mov rax, [CurrentGameState]: after the destructor's call
]
PCM_CALLS = [   # the vectors' _Tidy, as the moves call them
    ('VecCString_Tidy', 0x140094E90, 0x140329F85, 0x140329F00),          # CStaticModifier's move: _Pictures
    ('VecSharedModifier_Tidy', 0x140094330, 0x14032A1E5, 0x14032A0E0),   # CModifier's move: _OwnedSubModifiers
]
# monthly_spread (A: docs/PATCHES.md)
FUNCS += [('Province_MonthlyUpdateSerial', 0x1409F25A0)]
# province_modifiers_parallel (A: docs/PATCHES.md)
MPS_FUNCS = [('GreatProject_UpdateCachedData', 0x1407D02F0)]
FUNCS += MPS_FUNCS
MPS_SITES = [
    ('MPS_Start', 0x1409F25BC, 0x1409F25A0),            # mov r13, rcx; mov rax, [rcx+0x28]: after the prologue
    ('MPS_Modifiers', 0x1409F28B1, 0x1409F25A0),        # mov rcx, r13; call CalculateModifier
    ('MPS_AfterModifiers', 0x1409F28B9, 0x1409F25A0),   # after the call
]
SITES += MPS_SITES
# country_modifiers_parallel (A: docs/PATCHES.md)
MUC_SITES = [
    ('MUC_Start', 0x1402F369C, 0x1402F3670),            # movzx r13d, dl; mov r12, rcx: after the prologue
    ('MUC_Modifiers', 0x1402F642D, 0x1402F3670),        # mov rcx, r12; call CalculateModifier
    ('MUC_AfterModifiers', 0x1402F6435, 0x1402F3670),   # after the call
    ('MUC_Epilogue', 0x1402F7DB8, 0x1402F3670),         # mov rbx, [rsp+0x368]
]
SITES += MUC_SITES
# army_pass_parallel (A: docs/PATCHES.md); CArmy::DailyUpdate lies in several .pdata parts
ARMY_SITES = [
    ('ADU_Attrition', 0x1401A2E84, 0x1401A2E84),       # mov dword ptr [rsp+0x28], -1: before GetAttritionLevel
    ('ADU_Epilogue', 0x1401A2FA4, 0x1401A2ECE),        # mov rbx, [rsp+0x58]
    ('DU_CountriesDone', 0x14075B28A, 0x14075ADA0),    # xor edx, edx: after DailyUpdateSerialCountry
    ('TE_Entry', 0x1401967AE, 0x140195E40),            # mov rdx, [rcx+8]: push_back into a province's entries
    ('TE_EntryDone', 0x1401967CC, 0x140195E40),        # after it
]
SITES += ARMY_SITES
ARMY_CALLS = [
    ('Army_GetAttritionLevel', 0x1401A50B0, 0x1401A2E9F, 0x1401A2E84),
    ('Date_GetYear', 0x1400CFDA0, 0x1401A2F48, 0x1401A2ECE),
    ('Date_GetDayOfYear', 0x1400CFE40, 0x1401A2F5A, 0x1401A2ECE),
    ('TE_UpdateArmy', 0x140195E40, 0x1401A2F9F, 0x1401A2ECE),
    ('TE_VersionEmplace', 0x140198E70, 0x140195EA6, 0x140195E40),
    ('TE_EntryGrow', 0x140142340, 0x1401967C7, 0x140195E40),
]
ARMY_RIPS = [('TE_Instance', 0x14240F870, 0x1401A2ECE)]
RIPS_GOG += ARMY_RIPS
# war_days_spread, army_power_weekly
FUNCS += [
    ('Diplomacy_Clear', 0x1404E0C60),                 # CDiplomacy::Clear(this): patches/DiplomacyClear.cpp
    ('Country_UpdateOpinionCacheAll', 0x14038B0C0),   # CCountry::UpdateOpinionCache(this, bool)
    ('CB_UpdateIfNeeded', 0x1404425C0),               # CCountryCasusBellis::UpdateCasusBellisIfNeeded(this, fileline)
]
POWER_GOG = [('Country_CalculateArmyPower', 0x14093B9C0), ('Country_CalculateMilitaryPower', 0x14093BCA0)]
FUNCS += POWER_GOG
POWER_SITES = [   # army_power_weekly
    ('DUS_Power', 0x1402EE485, 0x1402EE230),       # lea rdi, [r14+0x28C0]: the block of the three powers
    ('DUS_PowerDone', 0x1402EE4E4, 0x1402EE230),   # mov eax, [rax+0x1DD0]: after it, rax = the game state
]
SITES += POWER_SITES
SPREAD_CALLS = [   # by their calls in MonthlyUpdate: the ParallelFor3 instances are alike byte for byte
    ('Par_ProvinceMonthly', 0x14077FAC0, 0x14075CB0F, 0x14075C850),
    ('Random_GetIntegersForMacro', 0x1414C1030, 0x14075CE1C, 0x14075C850),
    ('Par_CountryMonthly', 0x14077DC20, 0x14075CE45, 0x14075C850),
    ('Par_CountryFavors', 0x14077E0D0, 0x14075CE69, 0x14075C850),
    ('Par_CountryPowerBalance', 0x14077FF70, 0x14075CE8D, 0x14075C850),
]
# names whose patch checks them and does without (see above)
OPTIONAL = {'Diplomacy_Clear', 'Province_MonthlyUpdateSerial'} | {name for name, *_ in SPREAD_CALLS + POWER_GOG +
                                                                  POWER_SITES + MPS_FUNCS + MPS_SITES + MUC_SITES +
                                                                  ARMY_SITES + ARMY_CALLS + ARMY_RIPS}
RETS = [   # name, return address, function containing the call, expected callee
    ('Ret_DailyUpdateSerial_UpdateEstates', 0x1402EF520, 0x1402EE230, 'Country_UpdateEstates'),
    ('Ret_MonthlyUpdate_CountrySerial', 0x14075CF08, 0x14075C850, 'Country_MonthlyUpdateSerial'),
    ('Ret_DailyUpdateSerialCountry_Country', 0x14075A3D0, 0x14075A290, 'Country_DailyUpdateSerial'),
    ('Ret_CalculateNeighborPaths_TraceCallStack', 0x140A40593, 0x140A40530, 'PdxTraceCallStack'),
    ('Ret_AudioMusicCreate_Open', 0x14168EABD, 0x14168E8C4, 'AudioMusicOpen'),   # a .pdata part of AudioMusicCreate
]
RIPS = [   # name, target, function with an instruction that addresses it
    ('CurrentGameState_pInstance', 0x142323CF8, 0x14075A670),   # DailyUpdateAI
    ('RenderIntervalTable', 0x141C1CBE8, 0x140769060),          # RenderFrameIfNeeded, its only reader
    ('Str_SetArmyTraditionFileline', 0x141C45900, 0x1403570A0),
    ('Str_SetNavyTraditionFileline', 0x141C45950, 0x140357170),
    ('Lexer_nBase', 0x14233B9A0, 0x1416F2490),          # CLexer::_nBase, as CWriter::Write compares a token with it
    ('Lexer_nUsedLookup', 0x14233B9A4, 0x1416F2490),    # CLexer::_nUsedLookupIndicies
    ('CountryDataBase_pInstance', 0x142321750, 0x1402F9C00),   # CCountryDataBase::_pInstance, as UpdateTrust reads it
]
CALLS = [   # name, target, the call instruction, function containing it
    # its start differs on Steam (an extra call); RenderFrameIfNeeded calls it
    ('Application_UpdateOneFrame', 0x1414BC400, 0x140769172, 0x140769060),
    # the static CRT's std::mutex lock/unlock, as the picture verifier calls them
    ('Mtx_lock', 0x1419FD64C, 0x1408D7339, 0x1408D7300),
    ('Mtx_unlock', 0x1419FD670, 0x1408D7379, 0x1408D7300),
    # std::string::assign(const char*, size_t): the last one in ProcessSourceForArguments, into the source
    ('StdString_Assign', 0x140095140, 0x140DB031F, 0x140DAFF80),
    # PhysFS helpers, as __PHYSFS_platformStat calls them
    ('Physfs_FileTimeToUnix', 0x1419EEEA0, 0x1419EFF90, 0x1419EFE50),
    ('Physfs_WinErrMap', 0x1419F0610, 0x1419EFF35, 0x1419EFE50),
    ('Physfs_SetErrorCode', 0x1419E2190, 0x1419F003F, 0x1419EFE50),
    # what AudioMusicCreate does with AudioMusicOpen's result (in the .pdata part of it that holds the call)
    ('Ogg_Clear', 0x1417F0700, 0x14168EAC8, 0x14168E8C4),
    ('Operator_DeleteSized', 0x141723170, 0x14168EAD5, 0x14168E8C4),
    # saves (patches/SaveWriter.cpp): CWriter::WriteUniformWithSpace<CArray<short>> - its start is shared by the other
    # instances of the template, so found through CCountry::WriteMembers' call; the CWriter helpers it calls (its
    # .pdata part 0x140421290); CMemoryFile's constructor and destructor as CGameStateSaveTask::operator() calls them
    ('Writer_WriteUniformShorts', 0x140421270, 0x1402DF1E0, 0x1402DC660),
    ('Writer_WriteLabel', 0x1416F2EA0, 0x140421298, 0x140421290),
    ('Writer_WriteStartList', 0x1416F2370, 0x1404212A0, 0x140421290),
    ('Writer_WriteIndent', 0x1416F2180, 0x1404212A8, 0x140421290),
    ('Writer_WriteNewLine', 0x1416F20C0, 0x140421302, 0x140421290),
    ('Writer_WriteEndList', 0x1416F2400, 0x14042130A, 0x140421290),
    ('MemoryFile_Ctor', 0x141708840, 0x1405CE61D, 0x1405CE0C0),
    ('MemoryFile_Dtor', 0x141708980, 0x1405CEC08, 0x1405CE0C0),
    # CModifier::operator+=(this, const CModifier&): its first .pdata part is 5 instructions, too short to be unique;
    # found through CCountryCachedData::CalculateModifiersFromSubjectToOverlord's call
    ('Modifier_AddAssign', 0x1408E9650, 0x14093D027, 0x14093CC70),
    # operator new[] as CModifier::operator+= grows its element array (its .pdata part 0x1408E9680)
    ('Operator_NewArray', 0x141A1CF90, 0x1408E9751, 0x1408E9680),
]
DISPS = [   # name, GOG offset, function with an instruction [reg + offset] (the first one is used)
    ('Idler_pGameSpeed', 0x408, 0x140812B20),     # CInGameIdler::Idle, this = r13
    ('Idler_pApplication', 0x328, 0x140769060),   # RenderFrameIfNeeded: graphics owner -> application
]
# The values in the Steam build (TimeDateStamp 0x66FE6AB9, release_1.37.5).
STEAM = {
    'GameState_HandleDailyTick': 0x140758430, 'GameState_DailyUpdate': 0x14075BBE0,
    'GameState_DailyUpdateSerialCountry': 0x14075B0D0, 'GameState_DailyUpdateAI': 0x14075B4B0,
    'GameState_DailyUpdateProvinces': 0x14075B2D0, 'GameState_MonthlyUpdate': 0x14075D690,
    'GameState_Tick': 0x140757AD0, 'InGameIdler_Idle': 0x1408137C0, 'EU4Application_Update': 0x14020F810,
    'GameSpeed_IsActuallyPaused': 0x1407E01B0, 'EU3Idler_IsMultiplayerWithPlayers': 0x1406EAA10,
    'Country_DailyUpdateSerial': 0x1402EE280, 'Country_CalculateModifier': 0x140327DC0,
    'Country_SetArmyTradition': 0x1403571D0, 'Country_SetNavyTradition': 0x1403572A0,
    'Country_CheckDiplomacyChange': 0x1402EE070, 'Country_UpdateEstates': 0x14037C730,
    'EstateType_IsValidForCountry': 0x140723120, 'Country_HasEstate': 0x14037BEC0,
    'Country_MonthlyUpdateSerial': 0x1402F36C0,
    'Version_SetupFromManifestFile': 0x14171CDF0, 'EU4Application_LoadDatabases': 0x140208620,
    'PdxTraceCallStack': 0x1414D6110, 'ModifierPictureVerifierTask_Run': 0x1408D80D0,
    'Mtx_lock': 0x141A139CC, 'Mtx_unlock': 0x141A139F0, 'Ret_CalculateNeighborPaths_TraceCallStack': 0x140A415D3,
    'Ret_DailyUpdateSerial_UpdateEstates': 0x1402EF570, 'Ret_MonthlyUpdate_CountrySerial': 0x14075DD48,
    'Ret_DailyUpdateSerialCountry_Country': 0x14075B210,
    'CurrentGameState_pInstance': 0x14233FE78, 'RenderIntervalTable': 0x141C33E18,
    'Str_SetArmyTraditionFileline': 0x141C5CBA8, 'Str_SetNavyTraditionFileline': 0x141C5C9F0,
    'Application_UpdateOneFrame': 0x1414C25A0,
    'Idler_pGameSpeed': 0x418, 'Idler_pApplication': 0x330,
    'MetaScript_ProcessSourceForArguments': 0x140DB1800, 'MetaScript_ProcessSourceForMacros': 0x140DB1410,
    'StdString_Assign': 0x140095110,
    'Physfs_PlatformStat': 0x141A061D0, 'Physfs_DoOpen': 0x141A06840, 'Physfs_PlatformDelete': 0x141A05860,
    'Physfs_PlatformMkDir': 0x141A05E80, 'Physfs_FileTimeToUnix': 0x141A05220, 'Physfs_WinErrMap': 0x141A06990,
    'Physfs_SetErrorCode': 0x1419F8510, 'Physfs_ZipRead': 0x141A07A10,
    'EU4Application_InitEU4': 0x140200810, 'TriggerOptimizer_GetProfileGuidedRank': 0x140B9B4E0,
    'LoadAssetsAudio': 0x1415C9C10, 'AudioMusicOpen': 0x1416A9A40, 'Ret_AudioMusicCreate_Open': 0x1416A4C6D,
    'Ogg_Clear': 0x141806A80, 'Operator_DeleteSized': 0x1417394F0,
    'SaveHelper_Autosave': 0x1405CBB00, 'SaveHelper_Save': 0x1405CBDE0, 'Save_MoveLocalSaveToBackup': 0x1405C5170,
    'GameState_Save': 0x14074BA20, 'GameStateSaveTask_Run': 0x1405CE5F0, 'SaveGame_SaveToSaveGame': 0x1414E3F00,
    'Zip_AddFile': 0x14153B9A0, 'Zip_WriteDeflateCompressed': 0x14153C790, 'Zip_ExtractFile': 0x14153BCE0,
    'GameState_LoadLoader': 0x14074B8A0, 'GameSetup_LoadFile': 0x140D84B80, 'Writer_WriteFixed': 0x140246BC0, 'SaveGameLoader_UnzipFile': 0x1405CD120,
    'Writer_WriteUniformShorts': 0x1404213A0, 'Writer_WriteLabel': 0x141709280, 'Writer_WriteStartList': 0x141708750,
    'Writer_WriteIndent': 0x141708560, 'Writer_WriteNewLine': 0x1417084A0, 'Writer_WriteEndList': 0x1417087E0,
    'MemoryFile_Ctor': 0x14171EBC0, 'MemoryFile_Dtor': 0x14171ED00,
    'Lexer_nBase': 0x142357B2C, 'Lexer_nUsedLookup': 0x142357B28,
    'Country_RefreshKnowledge': 0x14093FE30,
    'Country_UpdateOpinionCachePair': 0x14038B340,
    'Modifier_GetValue': 0x1408E6BD0, 'CountryCachedData_GetModifiers': 0x14093D750,
    'Modifier_AddAssign': 0x1408EA420,
    'Operator_NewArray': 0x141A33310,
    'CountryDataBase_pInstance': 0x14233D8D0,
    'Country_CalculateIsFriend': 0x14035A470,
    'Country_GetTopOverlord': 0x1403D7C00,
    'Province_IsOverseas': 0x1409FABE0,
    'Province_IsAdjacentToEmpireProvince': 0x140A1D330,
    'Papacy_AccessInstanceData': 0x140A47DB0,
    'Province_SetCulture': 0x140A15C60,
    'Province_SetOwner': 0x140A00270,
    'GameState_ChangeTags': 0x140763B70,
    'InGameIdler_InitGameData': 0x14081AB20,
    'Country_GetToleranceInProvince': 0x1402FFC60,
    'Country_GetToleranceWithModifier': 0x1403003B0,
    'Unit_GetAnyModifierBoolean': 0x140D40AE0,
    'Unit_GetAnyModifierValue': 0x140D40790,
    'ArmyTargetSearch_FindNextTarget': 0x1401022B0,
    'PathFind_Find': 0x14096C520,
    'NeighborFinder_FindValidNeighbors': 0x140195750,
    'Country_IsInTradeRange': 0x1403520D0,
    'Army_HaveAccess': 0x1401A2280,
    'TradeNode_FindNodeDownStream': 0x140B5BD90,
    'WorkSet_Start': 0x1401798A0,
    'WorkSet_SpinTryStealWait': 0x140179E90,
    'LoadingScreen_UpdateFunc': 0x1405C4460,
    'Ret_WillFortsBlock_AnyModifierBoolean': 0x140D45296,
    'Ret_MovementSpeed_AnyModifierValue': 0x1401A698D,
    'RK_LoopHead': 0x140941480,
    'RK_Pair': 0x14094152D,
    'RK_Walk': 0x140941DC7,
    'RK_WalkEnd': 0x140941FD7,
    'RK_PairsDone': 0x1409420B1,
    'RebelIndex': 0x14233D8A4,
    'PirateIndex': 0x14233D8D8,
    'NativesIndex': 0x14233D8DC,
    'Map_pInstance': 0x14233FED8,
    'ModifierDefs_pData': 0x142358080,
    # fleet cannons: GetTotalNumOfCannons, ~CModifier, GetCannons, CNavy's constructor found by masked bytes, the callees
    # by GetTotalNumOfCannons' calls in order; each the same instruction for instruction (docs/PATCHES.md)
    'Unit_GetTotalNumOfCannons': 0x140D54600, 'Modifier_Dtor': 0x140094370, 'Navy_vtable': 0x141CCA7E0,
    'SubUnit_GetDrillModifier': 0x140AE7230, 'SubUnit_GetRegimentCategoryModifier': 0x140AE7600,
    'MercenaryCompany_GetModifier': 0x140900070, 'Leader_GetPersonality': 0x140866900,
    'SubUnit_GetTechCountry': 0x140ADF040, 'Navy_GetFlagship': 0x140913350,
    # country pairs: MonthlyUpdateSerial is byte for byte the GOG one (rel32 and RIP displacements aside), so the sites,
    # calls and return addresses sit at the same offsets; the callees compared instruction for instruction: the same but
    # CheckExpirations' frame and one more argument to its event call (docs/PATCHES.md)
    'MUS_PairsLoop': 0x1402F3EF9, 'MUS_PairsDone': 0x1402F40A5, 'MUS_RowsStart': 0x1402F40B4,
    'MUS_RowsLoop': 0x1402F40BE, 'MUS_RowsDone': 0x1402F4217,
    'Diplo_CheckExpirations': 0x140A6BEE0, 'Diplo_CheckCBExpirations': 0x140A6BCF0, 'Diplo_UpdateTruce': 0x140A675B0,
    'Diplo_UpdateSpyNetwork': 0x140A67550, 'Diplo_RemoveOpinion': 0x140A6FFE0,
    'DiploView_UpdateDiplomaticInformation': 0x140F01DC0, 'DefaultDate': 0x141FD13C4,
    'Ret_MUS_CheckExpirations': 0x1402F4093, 'Ret_MUS_CheckCBExpirations': 0x1402F4056,
    'Ret_MUS_UpdateTruce': 0x1402F410B, 'Ret_MUS_UpdateSpyNetwork': 0x1402F411F,
    # province modifiers reset in place: CalculateModifier, the constructor, the moves, the destructor, Calculate and the
    # vectors' _Tidy byte for byte the GOG ones (rel32 and RIP displacements aside); the _Tidy by the moves' calls
    'Country_UpdateOpinionCacheAll': 0x14038B1F0, 'CB_UpdateIfNeeded': 0x1404426F0,
    'Province_CalculateModifier': 0x1409F9500, 'ProvinceModifiers_Ctor': 0x14095C560, 'PCM_Rebuild': 0x1409F9559,
    'PCM_AfterDtor': 0x1409F9581, 'VecCString_Tidy': 0x140094E60, 'VecSharedModifier_Tidy': 0x140094300,
    # work_spread and CDiplomacy::Clear: the functions cut or hooked and all they call directly, with the modifiers' step
    # tables (0x141CD0430, 0x141CCC340), are the GOG ones instruction for instruction, stack frames and line numbers
    # included, but for message windows and CEU3Idler's shifted fields (docs/PATCHES.md)
    'Diplomacy_Clear': 0x1404E0D90,
    'Province_MonthlyUpdateSerial': 0x1409F35C0, 'Par_ProvinceMonthly': 0x140780880,
    'Random_GetIntegersForMacro': 0x1414C74C0, 'Par_CountryMonthly': 0x14077E9E0, 'Par_CountryFavors': 0x14077EE90,
    'Par_CountryPowerBalance': 0x140780D30,
    'Country_CalculateArmyPower': 0x14093C790, 'Country_CalculateMilitaryPower': 0x14093CA70,
    'DUS_Power': 0x1402EE4D5, 'DUS_PowerDone': 0x1402EE534,
    'GreatProject_UpdateCachedData': 0x1407D0F80, 'MPS_Start': 0x1409F35DC, 'MPS_Modifiers': 0x1409F38D1,
    'MPS_AfterModifiers': 0x1409F38D9,
    'MUC_Start': 0x1402F36EC, 'MUC_Modifiers': 0x1402F647D, 'MUC_AfterModifiers': 0x1402F6485,
    'MUC_Epilogue': 0x1402F7E08,
    'ADU_Attrition': 0x1401A2E54, 'ADU_Epilogue': 0x1401A2F74, 'DU_CountriesDone': 0x14075C0CA,
    'TE_Entry': 0x14019677E, 'TE_EntryDone': 0x14019679C, 'Army_GetAttritionLevel': 0x1401A5080,
    'Date_GetYear': 0x1400CFD70, 'Date_GetDayOfYear': 0x1400CFE10, 'TE_UpdateArmy': 0x140195E10,
    'TE_VersionEmplace': 0x140198E40, 'TE_EntryGrow': 0x140142310, 'TE_Instance': 0x14242BA00,
}
MIN_BYTES = 12       # shortest pattern accepted even when shorter ones are unique
MARGIN_INSNS = 2     # instructions added after the fit, so the pattern stays unique in a slightly different build
MAX_INSNS = 40


class Image:
    def __init__(self, path):
        self.data = open(path, 'rb').read()
        pe = struct.unpack_from('<I', self.data, 0x3C)[0]
        nsec = struct.unpack_from('<H', self.data, pe + 6)[0]
        opt = struct.unpack_from('<H', self.data, pe + 20)[0]
        self.stamp = struct.unpack_from('<I', self.data, pe + 8)[0]
        self.sections = []
        for i in range(nsec):
            o = pe + 24 + opt + i * 40
            name = self.data[o:o + 8].rstrip(b'\0').decode()
            vsize, va, rsize, raw = struct.unpack_from('<IIII', self.data, o + 8)
            self.sections.append((name, va, vsize, raw, rsize))
        name, va, vsize, raw, rsize = next(s for s in self.sections if s[0] == '.text')
        self.text_rva, self.text = va, self.data[raw:raw + min(vsize, rsize)]
        # function ranges from the exception directory (leaf functions without unwind data are missing)
        _, pva, pvsize, praw, _ = next(s for s in self.sections if s[0] == '.pdata')
        self.func_end = {}
        for o in range(praw, praw + pvsize - 11, 12):
            b, e, _ = struct.unpack_from('<III', self.data, o)
            if b:
                self.func_end.setdefault(IMAGE_BASE + b, IMAGE_BASE + e)

    def read(self, va, n):
        rva = va - IMAGE_BASE
        for _, sva, vsize, raw, rsize in self.sections:
            if sva <= rva < sva + vsize:
                return self.data[raw + rva - sva: raw + rva - sva + n]
        raise ValueError(hex(va))


def function(img, cs, start):
    """The function's instructions: up to its .pdata end, or (a leaf function) up to the int3 padding after it."""
    end = img.func_end.get(start)
    out = []
    for ins in cs.disasm(img.read(start, (end - start) if end else 0x2000), start):
        if end is None and ins.bytes == b'\xcc':
            break
        out.append(ins)
    return out


def masked(ins):
    """The instruction's bytes, None where they depend on where code and data sit or on the size of the stack frame."""
    b = list(ins.bytes)
    ops = ins.operands
    # sub/add rsp, imm: the frame size, which depends on what the compiler inlined
    if ins.id in (X86_INS_SUB, X86_INS_ADD) and len(ops) == 2 and ops[0].type == X86_OP_REG and \
            ops[0].reg == X86_REG_RSP and ops[1].type == X86_OP_IMM:
        for k in range(ins.imm_offset, ins.imm_offset + ins.imm_size):
            b[k] = None
    # lea rbp, [rax - 0x138] after mov rax, rsp: where the frame pointer sits inside the frame
    if ins.id == X86_INS_LEA and ops[0].type == X86_OP_REG and ops[0].reg == X86_REG_RBP:
        for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
            b[k] = None
    for op in ops:
        if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
            for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
                b[k] = None
        # [rsp + x], [rbp + x]: locals and spills, laid out differently in a differently sized frame. Offsets from
        # other registers are struct fields and stay (the few that differ between builds are DISPS).
        if op.type == X86_OP_MEM and op.mem.base in (X86_REG_RSP, X86_REG_RBP):
            for k in range(ins.disp_offset, ins.disp_offset + ins.disp_size):
                b[k] = None
        # [base + index*scale + rva]: a static array indexed from the image base (struct offsets here are < 64 KB)
        if op.type == X86_OP_MEM and op.mem.base != X86_REG_RIP and ins.disp_size == 4 and abs(op.mem.disp) >= 0x100000:
            for k in range(ins.disp_offset, ins.disp_offset + 4):
                b[k] = None
        if op.type == X86_OP_IMM and (ins.group(CS_GRP_CALL) or ins.group(CS_GRP_JUMP)) and ins.imm_size == 4:
            for k in range(ins.imm_offset, ins.imm_offset + 4):
                b[k] = None
    return b


def matches(img, pattern, limit=2):
    """Offsets in .text of the first `limit` matches."""
    rx = re.compile(b''.join(b'.' if x is None else re.escape(bytes([x])) for x in pattern), re.DOTALL)
    out = []
    for m in rx.finditer(img.text):
        out.append(m.start())
        if len(out) >= limit:
            break
    return out


def result(img, pos, kind, off, end):
    """What Sig.cpp computes from a match at .text offset pos."""
    va = IMAGE_BASE + img.text_rva + pos
    if kind in ('Func', 'Ret', 'Site'):
        return va + off
    if kind in ('Rip', 'Call'):
        return va + end + struct.unpack_from('<i', img.text, pos + off)[0]
    if kind == 'Rva':
        return IMAGE_BASE + struct.unpack_from('<I', img.text, pos + off)[0]
    if kind == 'Disp':
        return struct.unpack_from('<I', img.text, pos + off)[0]
    raise ValueError(kind)


def text(pattern):
    return ' '.join('??' if x is None else f'{x:02X}' for x in pattern)


def fit(gog, others, seq, i, kind, want_gog, want_others, fixed_start=False):
    """The shortest window of seq around seq[i] (from seq[0] when fixed_start) that matches exactly once in the GOG
    build at its own place and exactly once in each other build with the expected value there; then the margin.
    Returns (pattern, off, end)."""
    def pat(lo, hi):
        out = []
        for k in range(lo, hi + 1):
            b = masked(seq[k])
            if k == i and kind == 'Disp':
                for j in range(seq[k].disp_offset, seq[k].disp_offset + 4):
                    b[j] = None
            out += b
        return out

    def offsets(lo):
        pre = sum(len(ins.bytes) for ins in seq[lo:i])
        ins = seq[i]
        if kind == 'Func':
            return 0, 0
        if kind == 'Ret':
            return pre + ins.size, 0
        if kind == 'Site':
            return pre, 0
        if kind == 'Call':
            return pre + 1, pre + 5
        return pre + ins.disp_offset, pre + ins.size   # Rip, Rva, Disp

    def ok(lo, hi):
        p = pat(lo, hi)
        if len(p) < MIN_BYTES:
            return False
        off, end = offsets(lo)
        g = matches(gog, p)
        if g != [seq[lo].address - IMAGE_BASE - gog.text_rva]:
            return False
        assert result(gog, g[0], kind, off, end) == want_gog
        for img, want in zip(others, want_others):
            m = matches(img, p)
            if len(m) != 1 or result(img, m[0], kind, off, end) != want:
                return False
        return True

    for n in range(1, MAX_INSNS + 1):
        los = [0] if fixed_start else range(i, max(-1, i - n), -1)   # forward first, then shift back
        found = next(((lo, lo + n - 1) for lo in los if lo + n - 1 < len(seq) and lo + n - 1 >= i and ok(lo, lo + n - 1)),
                     None)
        if found:
            break
    else:
        raise SystemExit(f'no pattern fits both builds around 0x{seq[i].address:X}')
    lo, hi = found
    for _ in range(MARGIN_INSNS):
        if hi + 1 < len(seq) and ok(lo, hi + 1):
            hi += 1
        elif not fixed_start and lo > 0 and ok(lo - 1, hi):
            lo -= 1
        else:
            break
    return (pat(lo, hi),) + offsets(lo)


def main(gog_exe, steam_exe, out):
    gog, steam = Image(gog_exe), Image(steam_exe)
    cs = Cs(CS_ARCH_X86, CS_MODE_64)
    cs.detail = True
    rows = []   # name, kind, pattern, off, end, GOG value, Steam value, callee, optional

    def add(name, kind, seq, i, want, callee=None, fixed_start=False):
        p, off, end = fit(gog, [steam], seq, i, kind, want, [STEAM[name]], fixed_start)
        rows.append((name, kind, p, off, end, want, STEAM[name], callee, name in OPTIONAL))

    for name, va in FUNCS:
        add(name, 'Func', function(gog, cs, va), 0, va, fixed_start=True)
    for name, ret, within, callee in RETS + RETS_GOG:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.address + ins.size == ret)
        assert seq[i].bytes[0] == 0xE8, name
        add(name, 'Ret', seq, i, ret, callee)
    for name, ins_va, within in SITES:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.address == ins_va)
        add(name, 'Site', seq, i, ins_va)
    for name, target, within in RIPS + RIPS_GOG:
        seq = function(gog, cs, within)
        def kind(ins):
            for op in ins.operands:
                if op.type != X86_OP_MEM:
                    continue
                if op.mem.base == X86_REG_RIP and ins.address + ins.size + op.mem.disp == target:
                    return 'Rip'
                if op.mem.base != X86_REG_RIP and op.mem.disp == target - IMAGE_BASE:
                    return 'Rva'
            return None
        i = next(k for k, ins in enumerate(seq) if kind(ins))
        add(name, kind(seq[i]), seq, i, target)
    for name, target, call, within in CALLS + CANNON_CALLS + PAIRS_CALLS + PCM_CALLS + SPREAD_CALLS + ARMY_CALLS:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.address == call)
        assert seq[i].bytes[0] == 0xE8, name
        add(name, 'Call', seq, i, target)
    for name, value, within in DISPS:
        seq = function(gog, cs, within)
        i = next(k for k, ins in enumerate(seq) if ins.disp_size == 4 and any(
            op.type == X86_OP_MEM and op.mem.base not in (X86_REG_RIP, X86_REG_RSP, X86_REG_RBP) and op.mem.disp == value
            for op in ins.operands))
        add(name, 'Disp', seq, i, value)

    with open(out, 'w', newline='\n') as f:
        f.write('// Generated by tools/make_sigs.py from the GOG eu4.exe 1.37.5 (TimeDateStamp 0x%08X), checked against the\n'
                '// Steam one (0x%08X). Do not edit.\n' % (gog.stamp, steam.stamp))
        f.write('// name, kind, pattern, off, end, value in the GOG build, in the Steam build, where the result goes,\n'
                '// expected callee, optional\n')
        for name, kind, p, off, end, gv, sv, callee, optional in rows:
            f.write('{"%s", Kind::%s, "%s", %d, %d, 0x%X, 0x%X, &addr::%s, %s, %s},\n'
                    % (name, kind, text(p), off, end, gv, sv, name, '&addr::' + callee if callee else 'nullptr',
                       'true' if optional else 'false'))
    for name, kind, p, off, end, gv, sv, callee, optional in rows:
        print(f'{kind:4} {name:40} {len(p):3} bytes{"  optional" if optional else ""}')


if __name__ == '__main__':
    main(*sys.argv[1:4])
