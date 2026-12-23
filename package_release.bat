@echo off
setlocal DisableDelayedExpansion
title Package INFRA VR Release ZIP

:: Double-click / default-version wrapper (always packages version from InfraVR\core\version.h).
:: For custom release tags, invoke directly:
::   powershell -NoProfile -ExecutionPolicy Bypass -File tools\package_release.ps1 -Version ^<tag^>
set "REPO_DIR=%~dp0"
setlocal EnableDelayedExpansion
:: Clear inherited PSModulePath so Windows PowerShell 5.1 loads its own System32 modules
:: cleanly even when invoked from a parent PowerShell 7 (pwsh) shell (e.g. GitHub Actions).
set "PSModulePath="
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "!REPO_DIR!tools\package_release.ps1"
set "PKG_ERR=!ERRORLEVEL!"
endlocal & exit /b %PKG_ERR%
