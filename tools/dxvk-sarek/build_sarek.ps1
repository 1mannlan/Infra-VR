<#
.SYNOPSIS
    On-demand builder for a Vulkan 1.1/1.2 compatible DXVK-Sarek x86 d3d9.dll
    with ID3D9VkInterop* backport for INFRA VR (e.g. legacy NVIDIA 3D Vision drivers).
.DESCRIPTION
    Clones pythonlover02/DXVK-Sarek pinned to v1.15.0 (7c76eed9...), applies the
    minimal patch set from tools\dxvk-sarek\, and builds ONLY src/d3d9/d3d9.dll (x86)
    inside an archlinux:base-devel Docker container using MinGW-w64.
    Copy the resulting dxvk_d3d9.dll into <INFRA>\VR\dxvk_d3d9.dll.
.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\dxvk-sarek\build_sarek.ps1
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\dxvk-sarek\build_sarek.ps1 -NoEvictionPatch
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\dxvk-sarek\build_sarek.ps1 -PackageOnly
#>
[CmdletBinding()]
param(
    [switch]$NoEvictionPatch,
    [switch]$PackageOnly,
    [string]$OutDir = ''
)

$ErrorActionPreference = 'Stop'

$SarekRepo    = 'https://github.com/pythonlover02/DXVK-Sarek.git'
$SarekTag     = 'v1.15.0'
$SarekCommit  = '7c76eed915ee4b9f88039adf3afd7723a5c6eea8'
$BaseImage    = 'archlinux:base-devel'
$BuilderImage = 'infra-vr-dxvk-sarek-builder:latest'

$PatchDir  = $PSScriptRoot
$RepoRoot  = Split-Path -Parent (Split-Path -Parent $PatchDir)
$CacheRoot = Join-Path $RepoRoot '_deps_cache'
$SrcDir    = Join-Path $CacheRoot 'dxvk-sarek-src'
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $CacheRoot 'dxvk-sarek-out'
}
$OutDll = Join-Path $OutDir 'dxvk_d3d9.dll'
$OutZip = Join-Path $OutDir "dxvk-sarek-$SarekTag-vk11-interop.zip"
$OutSha = Join-Path $OutDir 'SHA256SUMS.txt'

$Patches = @(
    (Join-Path $PatchDir '0001-d3d9-add-vk-interop.patch')
)
if (-not $NoEvictionPatch) {
    $p2 = Join-Path $PatchDir '0002-d3d9-safe-managed-eviction.patch'
    if (Test-Path -LiteralPath $p2) { $Patches += $p2 }
}
$p3 = Join-Path $PatchDir '0003-fix-env-buffer-and-qi-log-spam.patch'
if (Test-Path -LiteralPath $p3) { $Patches += $p3 }

foreach ($p in $Patches) {
    if (-not (Test-Path -LiteralPath $p)) {
        throw "Required patch missing: $p"
    }
}

[void][System.IO.Directory]::CreateDirectory($CacheRoot)
[void][System.IO.Directory]::CreateDirectory($OutDir)

if (-not $PackageOnly) {
    # Verify Docker daemon is reachable
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $null = & docker info --format '{{.ServerVersion}}' 2>&1
    $dockerOk = ($LASTEXITCODE -eq 0)
    $ErrorActionPreference = $prevEap
    if (-not $dockerOk) {
        throw 'Docker daemon is not running. Start Docker Desktop and re-run this script.'
    }

    # 1. Clone or reset pinned DXVK-Sarek commit
    if (-not (Test-Path -LiteralPath (Join-Path $SrcDir '.git'))) {
        Write-Host "[1/4] Cloning DXVK-Sarek $SarekTag ($SarekCommit)..."
        git -c core.autocrlf=false clone --branch $SarekTag --depth 1 --recurse-submodules --shallow-submodules $SarekRepo $SrcDir
        if ($LASTEXITCODE -ne 0) { throw 'git clone failed.' }
    } else {
        Write-Host "[1/4] Resetting cached DXVK-Sarek checkout to $SarekCommit..."
        git -C $SrcDir reset --hard $SarekCommit
        if ($LASTEXITCODE -ne 0) {
            git -C $SrcDir fetch --depth 1 origin $SarekTag
            git -C $SrcDir checkout --force $SarekCommit
        }
        git -C $SrcDir clean -fdx -e build-win32
        git -C $SrcDir submodule update --init --recursive
    }

    $head = (git -C $SrcDir rev-parse HEAD).Trim()
    if ($head -ne $SarekCommit) {
        throw "Unexpected DXVK-Sarek HEAD '$head' (expected '$SarekCommit')."
    }

    # 2. Apply patches cleanly
    Write-Host "[2/4] Applying $($Patches.Count) patch(es)..."
    foreach ($p in $Patches) {
        Write-Host "      -> $(Split-Path -Leaf $p)"
        git -C $SrcDir apply --check --ignore-whitespace $p
        if ($LASTEXITCODE -ne 0) { throw "Patch check failed for $p" }
        git -C $SrcDir apply --ignore-whitespace $p
        if ($LASTEXITCODE -ne 0) { throw "Patch apply failed for $p" }
    }

    # 3. Build ONLY x86 src/d3d9/d3d9.dll inside cached archlinux:base-devel MinGW builder image
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $null = & docker image inspect $BuilderImage 2>&1
    $hasBuilder = ($LASTEXITCODE -eq 0)
    $ErrorActionPreference = $prevEap

    if (-not $hasBuilder) {
        Write-Host "[3/4] Preparing cached MinGW-w64 builder image ($BuilderImage)..."
        $dockerfile = @"
FROM $BaseImage
RUN pacman -Syu --needed --noconfirm git meson ninja mingw-w64-gcc glslang && pacman -Scc --noconfirm
"@
        $dockerfile = $dockerfile.Replace("`r`n", "`n")
        $dockerfile | docker build -t $BuilderImage -
        if ($LASTEXITCODE -ne 0) { throw 'Failed to build Docker MinGW-w64 builder image.' }
    }

    Write-Host "[3/4] Building x86 d3d9.dll in Docker ($BuilderImage)..."
    $srcMount = $SrcDir.Replace('\', '/')
    $outMount = $OutDir.Replace('\', '/')
    $containerCmd = @'
set -euo pipefail
git config --global --add safe.directory /src
rm -rf /src/build-win32
meson setup /src/build-win32 /src \
  --cross-file /src/build-win32.txt \
  --buildtype release \
  --strip \
  -Db_ndebug=if-release \
  -Dbuild_id=false \
  -Denable_d3d9=true \
  -Denable_dxgi=false \
  -Denable_ddraw=false \
  -Denable_d3d8=false \
  -Denable_d3d10=false \
  -Denable_d3d11=false
ninja -C /src/build-win32 src/d3d9/d3d9.dll
cp -f /src/build-win32/src/d3d9/d3d9.dll /out/dxvk_d3d9.dll
i686-w64-mingw32-strip --strip-unneeded /out/dxvk_d3d9.dll
echo '=== PE Import DLLs ==='
i686-w64-mingw32-objdump -p /out/dxvk_d3d9.dll | grep -i 'DLL Name:'
if i686-w64-mingw32-objdump -p /out/dxvk_d3d9.dll | grep -iE 'DLL Name:.*(libgcc|libstdc\+\+|libwinpthread)'; then
  echo '[ERROR] Unexpected external MinGW runtime DLL import!'
  exit 1
fi
'@
    $containerCmd = ($containerCmd.Replace("`r`n", "`n").TrimEnd("`n") + "`n")
    $containerScriptHost = Join-Path $OutDir '.build_sarek.sh'
    [System.IO.File]::WriteAllText($containerScriptHost, $containerCmd, (New-Object System.Text.UTF8Encoding($false)))
    try {
        docker run --rm `
            -v "${srcMount}:/src" `
            -v "${outMount}:/out" `
            $BuilderImage `
            bash /out/.build_sarek.sh
        if ($LASTEXITCODE -ne 0) { throw 'Docker build failed.' }
    } finally {
        if (Test-Path -LiteralPath $containerScriptHost) {
            Remove-Item -LiteralPath $containerScriptHost -Force -ErrorAction SilentlyContinue
        }
    }
}

# 4. Verify output, package release ZIP, and write SHA256SUMS.txt
if (-not (Test-Path -LiteralPath $OutDll)) {
    throw "Output DLL is missing: $OutDll"
}
$sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $OutDll).Hash.ToUpperInvariant()
$vi  = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($OutDll)
$sz  = (Get-Item -LiteralPath $OutDll).Length

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$stageDir = Join-Path $OutDir ("_pkg_stage_$PID")
if (Test-Path -LiteralPath $stageDir) { Remove-Item -LiteralPath $stageDir -Recurse -Force }
[void][System.IO.Directory]::CreateDirectory($stageDir)

try {
    Copy-Item -LiteralPath $OutDll -Destination (Join-Path $stageDir 'dxvk_d3d9.dll') -Force

    $installTxt = @"
INFRA VR - Optional DXVK-Sarek ($SarekTag) Vulkan 1.1 / 1.2 Build
[EXPERIMENTAL / UNTESTED ON LEGACY DRIVERS]
===================================================================

For legacy GPUs and drivers without Vulkan 1.3 support
(e.g. NVIDIA 3D Vision drivers 425.31 [Vulkan 1.1] and 452.06 [Vulkan 1.2]).
Verified locally for COM interop on modern Vulkan hardware, but untested
on legacy drivers - please report results (and VR\infra_vr_error.log if
anything fails) on GitHub Issues.

INSTALLATION
------------
IMPORTANT: Keep the file name as dxvk_d3d9.dll - do NOT rename it to d3d9.dll
and do NOT overwrite INFRA VR's own bin\d3d9.dll!

1. Recommended (INFRA VR dev / post-v0.2.0 with VR\dxvk_d3d9.dll override):
   Copy dxvk_d3d9.dll into your INFRA VR folder:
     <INFRA>\VR\dxvk_d3d9.dll   (right next to VR\config.txt)
   INFRA VR loads it automatically before bin\dxvk_d3d9.dll and preserves it
   across future mod updates.

2. On unmodified INFRA VR v0.2.0:
   Copy dxvk_d3d9.dll over:
     <INFRA>\bin\dxvk_d3d9.dll
   and (if the folder exists):
     <INFRA>\infra\bin\dxvk_d3d9.dll
   Then launch INFRA via Steam or start_infra_vr.bat.
   (Note: re-running install_vr.bat on v0.2.0 resets bin\dxvk_d3d9.dll to v3.1.1.)

REVERTING TO STOCK DXVK
-----------------------
Delete <INFRA>\VR\dxvk_d3d9.dll (or re-run install_vr.bat if you replaced bin\).

SOURCE & REPRODUCIBLE BUILD
---------------------------
Upstream base: https://github.com/pythonlover02/DXVK-Sarek ($SarekTag, $SarekCommit)
Patches & build script: https://github.com/1mannlan/Infra-VR/tree/main/tools/dxvk-sarek
"@
    [System.IO.File]::WriteAllText((Join-Path $stageDir 'INSTALL.txt'), $installTxt.Replace("`n", "`r`n"), $utf8NoBom)

    $licenseTxt = @"
DXVK / DXVK-Sarek - zlib/libpng license (Modified Binary Notice)
================================================================

Upstream DXVK:       https://github.com/doitsujin/dxvk
Upstream DXVK-Sarek: https://github.com/pythonlover02/DXVK-Sarek
Base Tag / Commit:   $SarekTag ($SarekCommit)
Modifications:       Backported ID3D9VkInteropInterface / ID3D9VkInteropTexture /
                     ID3D9VkInteropDevice and optional lightmap-safe managed
                     texture eviction for 32-bit Source Engine VR interop.
Patch Sources:       https://github.com/1mannlan/Infra-VR/tree/main/tools/dxvk-sarek

                  Copyright (c) 2017-2021 Philip Rebohle
                  Copyright (c) 2019-2021 Joshua Ashton

                          zlib/libpng license

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

- The origin of this software must not be misrepresented; you must not
  claim that you wrote the original software. If you use this software
  in a product, an acknowledgment in the product documentation would be
  appreciated but is not required.

- Altered source versions must be plainly marked as such, and must not
  be misrepresented as being the original software.

- This notice may not be removed or altered from any source distribution.
"@
    [System.IO.File]::WriteAllText((Join-Path $stageDir 'LICENSE-DXVK-SAREK.txt'), $licenseTxt.Replace("`n", "`r`n"), $utf8NoBom)

    [System.IO.File]::WriteAllText((Join-Path $stageDir 'SHA256SUMS.txt'), "$sha  dxvk_d3d9.dll`n", $utf8NoBom)

    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    if (Test-Path -LiteralPath $OutZip) { Remove-Item -LiteralPath $OutZip -Force }
    $zip = [System.IO.Compression.ZipFile]::Open($OutZip, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($f in (Get-ChildItem -LiteralPath $stageDir -File | Sort-Object Name)) {
            [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $zip, $f.FullName, $f.Name, [System.IO.Compression.CompressionLevel]::Optimal
            ) | Out-Null
        }
    } finally {
        $zip.Dispose()
    }
} finally {
    if (Test-Path -LiteralPath $stageDir) { Remove-Item -LiteralPath $stageDir -Recurse -Force -ErrorAction SilentlyContinue }
}

$zipSha = (Get-FileHash -Algorithm SHA256 -LiteralPath $OutZip).Hash.ToUpperInvariant()
$zipSz  = (Get-Item -LiteralPath $OutZip).Length
[System.IO.File]::WriteAllText($OutSha, "$sha  dxvk_d3d9.dll`n$zipSha  $(Split-Path -Leaf $OutZip)`n", $utf8NoBom)

Write-Host ''
Write-Host '[4/4] [OK] DXVK-Sarek x86 d3d9.dll ready & packaged!'
Write-Host "      DLL:         $OutDll ($sz bytes)"
Write-Host "      DLL SHA-256: $sha"
Write-Host "      ZIP:         $OutZip ($zipSz bytes)"
Write-Host "      ZIP SHA-256: $zipSha"
Write-Host "      ProductName: $($vi.ProductName)"
Write-Host "      Description: $($vi.FileDescription)"
Write-Host ''
Write-Host '      Install: copy dxvk_d3d9.dll to <INFRA>\VR\dxvk_d3d9.dll'
exit 0
