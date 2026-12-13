@echo off
rem Import HQ music from soundtrack files you own (see README.md in this folder).
rem   import_hq.cmd <game folder> <soundtrack folder> <output hqmusic folder> [more options for import_hq.py]
rem Example:
rem   import_hq.cmd "E:\Games\MOHF\game" "D:\Music\MOH Frontline OST" "E:\Games\MOHF\runtime\hqmusic"
setlocal
if "%~3"=="" (
  echo usage: import_hq.cmd ^<game folder^> ^<soundtrack folder^> ^<output hqmusic folder^> [--budget seconds] [--recursive]
  exit /b 2
)
set "PY="
where py >nul 2>nul && set "PY=py -3"
if not defined PY where python >nul 2>nul && set "PY=python"
if not defined PY (
  echo Python 3 is not installed. Install it with:  winget install Python.Python.3.12
  exit /b 2
)
%PY% -c "import numpy" >nul 2>nul || (
  echo Installing numpy for this user...
  %PY% -m pip install --user numpy || exit /b 2
)
set "GAME=%~1"
set "OST=%~2"
set "OUT=%~3"
shift & shift & shift
set "REST="
:more
if "%~1"=="" goto run
set "REST=%REST% %1"
shift
goto more
:run
%PY% "%~dp0import_hq.py" --game "%GAME%" --soundtrack "%OST%" --out "%OUT%" %REST%
exit /b %errorlevel%
