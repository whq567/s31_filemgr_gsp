@echo off
cd /d "%~dp0"
where py >nul 2>&1
if errorlevel 1 (
  python setup_cloud.py
) else (
  py -3 setup_cloud.py
)
pause
