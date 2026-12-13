@echo off
rem Sets the game up without the launcher: asks for your disc, then builds into %LOCALAPPDATA%\MOHF-Native.
rem usage: Setup.cmd ["disc.iso" ["game folder"]]
setlocal
set "ARGS="
if not "%~1"=="" set ARGS=-Disc "%~1"
if not "%~2"=="" set ARGS=%ARGS% -Data "%~2"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0native\setup_native.ps1" -Root "%~dp0." %ARGS%
pause
