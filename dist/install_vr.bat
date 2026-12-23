@echo off
setlocal DisableDelayedExpansion
set "PSModulePath="
title INFRA VR - Standalone Installer
if not exist "%~dp0VR\infra_vr_setup.ps1" (echo [ERROR] VR\infra_vr_setup.ps1 is missing. & exit /b 1)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0VR\infra_vr_setup.ps1" install %*
exit /b %ERRORLEVEL%
