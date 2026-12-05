cmake_minimum_required(VERSION 3.25)
project(EU4Perf VERSION 1.0.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # x64-windows-static, like eu4.exe

if(MSVC)
    add_compile_options(/W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
    add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

find_package(minhook CONFIG REQUIRED)
find_package(mimalloc CONFIG REQUIRED)   # patches/Heap.cpp: the game's heap on mimalloc, optionally on large pages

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
    src/Tick.h
    src/Tick.cpp
    src/CountryHooks.h
    src/CountryHooks.cpp
    src/patches/Patches.h
    src/patches/Tradition.cpp
    src/patches/FrameInterval.cpp
    src/patches/DaysPerFrame.cpp
    src/patches/DiplomacyChange.cpp
    src/patches/Estates.cpp
    src/patches/DeadTags.cpp
    src/patches/Heap.cpp
    src/patches/Prefetch.cpp
    src/measure/Counters.h
    src/measure/Counters.cpp
    src/measure/Measure.h
    src/measure/Measure.cpp)
target_include_directories(eu4perf PRIVATE src)
target_compile_definitions(eu4perf PRIVATE EU4PERF_VERSION="${PROJECT_VERSION}")
set_target_properties(eu4perf PROPERTIES OUTPUT_NAME "version")
target_link_options(eu4perf PRIVATE /MAP)   # build/version.map: addresses for crash reports and the TLS callback order
target_link_libraries(eu4perf PRIVATE minhook::minhook $<IF:$<TARGET_EXISTS:mimalloc-static>,mimalloc-static,mimalloc>
                      psapi advapi32 synchronization)

# Optional: -DEU4PERF_GAME_DIR=<folder with eu4.exe> copies version.dll there after each build.
set(EU4PERF_GAME_DIR "" CACHE PATH "EU4 install folder (eu4.exe); empty: no copy")
if(EU4PERF_GAME_DIR)
    add_custom_command(TARGET eu4perf POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DDLL=$<TARGET_FILE:eu4perf> -DGAME_DIR=${EU4PERF_GAME_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/DeployToGame.cmake
        VERBATIM)
endif()
