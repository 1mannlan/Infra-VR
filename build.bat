@echo off
setlocal DisableDelayedExpansion
title Build INFRA VR (d3d9.dll)

set "REPO_DIR=%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "MSBUILD="

if not exist "%VSWHERE%" (
    echo [ERROR] vswhere.exe not found at "%VSWHERE%".
    exit /b 1
)

for /f "usebackq delims=" %%I in (`"%VSWHERE%" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -find MSBuild\**\Bin\MSBuild.exe`) do (
    if not defined MSBUILD set "MSBUILD=%%I"
)

if not defined MSBUILD (
    echo [ERROR] Could not locate MSBuild.exe with MSVC C++ x86/x64 tools via vswhere.exe.
    exit /b 1
)

echo [1/3] Building InfraVR.sln (Release^|x86) using "%MSBUILD%"...
"%MSBUILD%" "%REPO_DIR%InfraVR.sln" /p:Configuration=Release /p:Platform=x86 /m /v:minimal
set "BUILD_ERR=%ERRORLEVEL%"

if "%BUILD_ERR%" NEQ "0" (
    echo [ERROR] Build failed with code %BUILD_ERR%.
    exit /b %BUILD_ERR%
)

echo [2/3] Running offline unit tests ^(Release\InfraVR_Tests.exe^)...
"%REPO_DIR%Release\InfraVR_Tests.exe"
set "TEST_ERR=%ERRORLEVEL%"
if "%TEST_ERR%" NEQ "0" (
    echo [ERROR] Unit tests failed with code %TEST_ERR%!
    exit /b %TEST_ERR%
)

echo [3/3] Staging Release\d3d9.dll into dist\bin\...
if not exist "%REPO_DIR%dist\bin" mkdir "%REPO_DIR%dist\bin"
copy /Y "%REPO_DIR%Release\d3d9.dll" "%REPO_DIR%dist\bin\d3d9.dll" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy Release\d3d9.dll to dist\bin\d3d9.dll
    exit /b 1
)
if exist "%REPO_DIR%thirdparty\steamaudio\lib\win32\phonon.dll" (
    copy /Y "%REPO_DIR%thirdparty\steamaudio\lib\win32\phonon.dll" "%REPO_DIR%dist\bin\phonon.dll" >nul
    if errorlevel 1 (
        echo [ERROR] Failed to copy thirdparty\steamaudio\lib\win32\phonon.dll to dist\bin\phonon.dll
        exit /b 1
    )
) else (
    echo [WARN] thirdparty\steamaudio\lib\win32\phonon.dll missing. Run powershell -ExecutionPolicy Bypass -File tools\fetch_deps.ps1
)
if not exist "%REPO_DIR%dist\bin\dxvk_d3d9.dll" (
    echo [WARN] dist\bin\dxvk_d3d9.dll missing. Run powershell -ExecutionPolicy Bypass -File tools\fetch_deps.ps1
)

echo [OK] Successfully built, tested, and verified dist\bin\d3d9.dll
exit /b 0
