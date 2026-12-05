@echo off
rem Configures (first time) and builds build\version.dll (EU4Perf). Arguments go to the first configure, e.g.
rem   build.bat -DEU4PERF_GAME_DIR="D:/GOG Games/Europa Universalis IV"
rem copies version.dll next to eu4.exe after each build, unless the game is running (cmake\DeployToGame.cmake).
rem The compiler is found with vswhere: the latest Visual Studio or Build Tools instance with the x64 MSVC toolset.
rem vcpkg comes from VCPKG_ROOT (x64-windows-static, see CMakePresets.json).
setlocal
if not defined VCPKG_ROOT (
  echo build.bat: set VCPKG_ROOT to the vcpkg checkout. 1>&2
  exit /b 1
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo build.bat: vswhere.exe not found, install Visual Studio Build Tools with the MSVC x64 toolset. 1>&2
  exit /b 1
)
set "VSDIR="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR (
  echo build.bat: vswhere found no Visual Studio or Build Tools instance with the MSVC x64 toolset. 1>&2
  exit /b 1
)
rem vcvars64 points VCPKG_ROOT at the vcpkg bundled with Visual Studio; keep the user's checkout.
set "USER_VCPKG_ROOT=%VCPKG_ROOT%"
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "VCPKG_ROOT=%USER_VCPKG_ROOT%"
cd /d "%~dp0"
if not exist build\build.ninja cmake --preset release %* || exit /b 1
cmake --build --preset release || exit /b 1
