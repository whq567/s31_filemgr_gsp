@echo off
setlocal
pushd "%~dp0" || exit /b 1
if not exist "start_gateway.py" goto missing
if not exist "gateway.py" goto missing
set S31_CMD_PAUSE=1
set "PYTHONUTF8=1"
set "PYEXE=%SystemRoot%\py.exe"
set "PYARGS=-3"
"%PYEXE%" -3 -c "import sys;sys.exit(sys.version_info < (3,11))" >nul 2>&1
if not errorlevel 1 goto launch
set "PYARGS="
for %%V in (314 313 312 311) do (
    if exist "%LocalAppData%\Programs\Python\Python%%V\python.exe" (
        set "PYEXE=%LocalAppData%\Programs\Python\Python%%V\python.exe"
        goto launch
    )
)
set "PYEXE=python.exe"
"%PYEXE%" -c "import sys;sys.exit(sys.version_info < (3,11))" >nul 2>&1
if not errorlevel 1 goto launch
echo Python 3.11 or later is required. Please install Python with the Windows launcher.
goto failed
:missing
echo Keep start_gateway.cmd, start_gateway.py and gateway.py in the same folder.
:failed
set "RESULT=1"
goto done
:launch
"%PYEXE%" %PYARGS% -X utf8 "%~dp0start_gateway.py" %1
set "RESULT=%ERRORLEVEL%"
:done
popd
pause
exit /b %RESULT%
