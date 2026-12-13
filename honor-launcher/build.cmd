@echo off
rem Build HonorLauncher.exe with the kit's llvm-mingw clang (or any MinGW gcc/clang on PATH).
rem usage: build.cmd [path to llvm-mingw]   -> dist\HonorLauncher.exe plus dist\fonts\
setlocal
cd /d "%~dp0"
set "LLVM=%~1"
if "%LLVM%"=="" set "LLVM=E:\Recomps\MOHFrontline-Recomp-v0.2.4-windows-x64\build\MOHFrontline-Recomp\tools\llvm-mingw"
set "PATH=%LLVM%\bin;%PATH%"
if not exist dist mkdir dist
if not exist dist\fonts mkdir dist\fonts
windres src\honor.rc -O coff -o dist\honor_res.o || exit /b 1
cc -O2 -std=gnu11 -municode -mwindows -D_WIN32_WINNT=0x0A00 -o dist\HonorLauncher.exe src\gfx.c src\ini.c src\games.c src\frontline.c src\ui.c src\plat_win32.c dist\honor_res.o -lshell32 -lcomdlg32 -lole32 -lgdi32 -luser32 -static || exit /b 1
del dist\honor_res.o
copy /y fonts\*.ttf dist\fonts\ >nul
echo built dist\HonorLauncher.exe
