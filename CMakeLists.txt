cmake_minimum_required(VERSION 3.25)
project(EU4Perf VERSION 1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # x64-windows-static, like eu4.exe

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

find_package(minhook CONFIG REQUIRED)
find_package(mimalloc CONFIG REQUIRED)
find_package(zlib-ng CONFIG REQUIRED)     # patches/SaveZip.cpp
find_package(libdeflate CONFIG REQUIRED)   # patches/StartupZip.cpp   # patches/Heap.cpp: the game's heap on mimalloc, optionally on large pages

add_library(eu4perf SHARED
    src/proxy/version.def
    src/proxy/VersionProxy.cpp
    src/DllMain.cpp
    src/Config.h
    src/Config.cpp
    src/Log.h
    src/Log.cpp
    src/Game.h
    src/Game.cpp
    src/Sig.cpp
    src/SigTable.inc
    src/Hook.h
    src/Hook.cpp
    src/MidHook.h
    src/MidHook.cpp
    src/Tick.h
    src/Tick.cpp
    src/CountryHooks.h
    src/CountryHooks.cpp
    src/SessionHooks.h
    src/SessionHooks.cpp
    src/patches/Patches.h
    src/patches/DiplomacyClear.cpp
    src/patches/Tradition.cpp
    src/patches/FrameInterval.cpp
    src/patches/DaysPerFrame.cpp
    src/patches/DiplomacyChange.cpp
    src/patches/Estates.cpp
    src/patches/DeadTags.cpp
    src/patches/MonthlySpread.cpp
    src/patches/ProvinceParallel.cpp
    src/patches/CountryParallel.cpp
    src/patches/ArmyPass.cpp
    src/patches/ArmyPower.cpp
    src/patches/WarDays.cpp
    src/patches/Heap.cpp
    src/patches/Prefetch.cpp
    src/patches/Startup.cpp
    src/patches/StartupMeta.cpp
    src/patches/StartupVfs.cpp
    src/patches/StartupZip.cpp
    src/patches/StartupTriggers.cpp
    src/patches/StartupMusic.cpp
    src/patches/SaveZip.cpp
    src/patches/SaveWake.cpp
    src/patches/SaveWriter.cpp
    src/patches/Modifiers.cpp
    src/patches/ArmySearch.cpp
    src/patches/ParforPool.cpp
    src/patches/PopsPacing.cpp
    src/patches/TradeDownstream.cpp
    src/patches/Cannons.cpp
    src/patches/CountryPairs.cpp
    src/patches/ProvinceRebuild.cpp
    src/patches/TradeRange.cpp
    third_party/bellows/src/modules/knowledge_index_core.hpp
    third_party/bellows/src/modules/knowledge_index.cpp
    third_party/nsyw/sdk/clausewitz_kit/src/physfs_vfs_cache.cpp
    third_party/nsyw/sdk/clausewitz_kit/src/metascript_expander.cpp
    src/measure/Counters.h
    src/measure/Counters.cpp
    src/measure/Measure.h
    src/measure/Measure.cpp
    src/measure/SaveTiming.h
    src/measure/SaveTiming.cpp
)
target_include_directories(eu4perf PRIVATE src third_party/nsyw third_party/bellows/src)
# EU4 Performance Accelerator's SDK files include each other by bare name (third_party/nsyw/README.md)
target_include_directories(eu4perf PRIVATE third_party/nsyw/sdk/algo_core/src third_party/nsyw/sdk/engine_core/src
                           third_party/nsyw/sdk/clausewitz_kit/src)
target_compile_definitions(eu4perf PRIVATE EU4PERF_VERSION="${PROJECT_VERSION}")
set_target_properties(eu4perf PROPERTIES OUTPUT_NAME "version")
target_link_options(eu4perf PRIVATE /MAP)   # build/version.map: addresses for crash reports and the TLS callback order
target_link_libraries(eu4perf PRIVATE minhook::minhook $<IF:$<TARGET_EXISTS:mimalloc-static>,mimalloc-static,mimalloc>
                      $<IF:$<TARGET_EXISTS:libdeflate::libdeflate_static>,libdeflate::libdeflate_static,libdeflate::libdeflate_shared>
                      zlib-ng::zlib
                      psapi advapi32 synchronization shell32 ole32)

# Optional: -DEU4PERF_GAME_DIR=<folder with eu4.exe> copies version.dll there after each build.
set(EU4PERF_GAME_DIR "" CACHE PATH "EU4 install folder (eu4.exe); empty: no copy")
if(EU4PERF_GAME_DIR)
    add_custom_command(TARGET eu4perf POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DDLL=$<TARGET_FILE:eu4perf> -DGAME_DIR=${EU4PERF_GAME_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployToGame.cmake
        VERBATIM)
endif()
