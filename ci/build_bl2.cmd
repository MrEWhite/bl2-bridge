@echo off
REM Builds one half of bl2-bridge.
REM   ci\build_bl2.cmd x86   -> _output\d3d9.dll             (client, 32-bit)
REM   ci\build_bl2.cmd x64   -> _output\.trex\NvRemixBridge.exe (server, 64-bit)
REM b_ndebug=true is required: without it bridge_cast falls back to dynamic_cast with live asserts
REM and the client is several milliseconds slower per frame (see README, Building).
setlocal
if "%~1"=="" (
  echo usage: build_bl2.cmd x86^|x64
  exit /b 1
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
if not defined VSPATH (
  echo Visual Studio with the C++ tools was not found.
  exit /b 1
)
call "%VSPATH%\VC\Auxiliary\Build\vcvarsall.bat" %1 >nul || exit /b 1
set CC=cl
set CXX=cl
cd /d "%~dp0.."
if not exist _bl2_%1\build.ninja (
  meson setup --buildtype release -Db_ndebug=true --backend ninja _bl2_%1 || exit /b 1
)
meson compile -C _bl2_%1 || exit /b 1
exit /b 0
