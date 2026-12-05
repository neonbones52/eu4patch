# Post-build step: copies version.dll next to eu4.exe (cmake -P, see CMakeLists.txt).
# Inputs: DLL (built file), GAME_DIR (folder with eu4.exe). Skips, without failing the build, when the folder has no
# eu4.exe or the game is running (the loaded version.dll is locked).
if(NOT EXISTS "${GAME_DIR}/eu4.exe")
    message(STATUS "deploy: ${GAME_DIR}/eu4.exe not found, version.dll not copied")
    return()
endif()
execute_process(COMMAND tasklist /FI "IMAGENAME eq eu4.exe" /NH OUTPUT_VARIABLE procs ERROR_QUIET)
if(procs MATCHES "eu4\.exe")
    message(WARNING "deploy: eu4.exe is running, version.dll not copied - close the game and build again")
    return()
endif()
file(COPY_FILE "${DLL}" "${GAME_DIR}/version.dll" RESULT err ONLY_IF_DIFFERENT)
if(err)
    message(WARNING "deploy: copying version.dll to ${GAME_DIR} failed: ${err}")
else()
    message(STATUS "deploy: version.dll -> ${GAME_DIR}")
endif()
