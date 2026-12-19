@echo off
setlocal
pushd "%~dp0" || exit /b 1
title S31 Editor
set "PYTHONUTF8=1"
set "ARG="
if /i "%~1"=="--check" set "ARG=--check"
set "EXE=python.exe"
set "OPT="
"%EXE%" -c "import sys,tkinter;sys.exit(sys.version_info < (3,11))" >nul 2>&1
if not errorlevel 1 goto launch
for %%V in (314 313 312 311) do (
  if exist "%LocalAppData%\Programs\Python\Python%%V\python.exe" (
    set "EXE=%LocalAppData%\Programs\Python\Python%%V\python.exe"
    goto launch
  )
)
set "EXE=py.exe"
set "OPT=-3"
"%EXE%" -3 -c "import sys,tkinter;sys.exit(sys.version_info < (3,11))" >nul 2>&1
if not errorlevel 1 goto launch
echo Install Python 3.11 or newer with Tcl/Tk, or open layout_editor.html for offline editing.
pause
exit /b 1
:launch
"%EXE%" %OPT% -B editor_host.py %ARG%
set "RC=%ERRORLEVEL%"
popd
if not "%RC%"=="0" pause
exit /b %RC%
