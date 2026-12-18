@echo off
title S31 ÊÓÆµ×ª»»
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0convert_video.ps1" %*
echo.
pause
