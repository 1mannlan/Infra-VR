<#
.SYNOPSIS
    Stages and packages an allowlisted INFRA VR release ZIP under dist\Infra-VR-<version>.zip.
.DESCRIPTION
    Invoked by package_release.bat (always packages the version defined in InfraVR\core\version.h)
    or directly via PowerShell with optional -Version <tag> for custom release builds.
#>
[CmdletBinding()]
param(
    [string]$Version = ''
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot

$rawVersion = $Version

$versionHeader = Join-Path $repoRoot 'InfraVR\core\version.h'
if (-not (Test-Path -LiteralPath $versionHeader)) {
    Write-Host '[ERROR] Missing InfraVR\core\version.h'
    exit 1
}
$verText = [System.IO.File]::ReadAllText($versionHeader, [System.Text.Encoding]::UTF8)
if ($verText -notmatch '(?m)^#define\s+INFRA_VR_VERSION_MAJOR\s+(\d+)') {
    Write-Host '[ERROR] Failed to parse INFRA_VR_VERSION_MAJOR from InfraVR\core\version.h'
    exit 1
}
$verMaj = [int]$Matches[1]
if ($verText -notmatch '(?m)^#define\s+INFRA_VR_VERSION_MINOR\s+(\d+)') {
    Write-Host '[ERROR] Failed to parse INFRA_VR_VERSION_MINOR from InfraVR\core\version.h'
    exit 1
}
$verMin = [int]$Matches[1]
if ($verText -notmatch '(?m)^#define\s+INFRA_VR_VERSION_PATCH\s+(\d+)') {
    Write-Host '[ERROR] Failed to parse INFRA_VR_VERSION_PATCH from InfraVR\core\version.h'
    exit 1
}
$verPat = [int]$Matches[1]

if ([string]::IsNullOrEmpty($rawVersion)) {
    $rawVersion = "v$verMaj.$verMin.$verPat"
}

if ([string]::IsNullOrEmpty($rawVersion) -or $rawVersion -notmatch '\A[A-Za-z0-9._-]+\z' -or $rawVersion -match '\.\.') {
    Write-Host '[ERROR] Invalid release version argument. Allowed characters: A-Za-z0-9._-'
    exit 1
}

$zipName  = "Infra-VR-$rawVersion.zip"
$distDir  = Join-Path $repoRoot 'dist'
$zipPath  = Join-Path $distDir $zipName
$runTag   = "${PID}_" + ([Guid]::NewGuid().ToString('N').Substring(0, 8))
$stageDir = Join-Path $repoRoot ("_release_stage_$runTag")

[void][System.IO.Directory]::CreateDirectory($distDir)

# Pre-flight dependency, bindings, and license verification
$fetchDepsScript   = Join-Path $repoRoot 'tools\fetch_deps.ps1'
$genBindingsScript = Join-Path $repoRoot 'tools\gen_bindings.ps1'

$global:LASTEXITCODE = 0
& $fetchDepsScript -CheckOnly
if ($LASTEXITCODE -ne 0) {
    Write-Host '[ERROR] Dependency SHA-256 check failed. Run tools\fetch_deps.ps1 first.'
    exit 1
}

$global:LASTEXITCODE = 0
& $genBindingsScript -CheckOnly
if ($LASTEXITCODE -ne 0) {
    Write-Host '[ERROR] Action manifest / bindings validation failed.'
    exit 1
}

$requiredFiles = @(
    'dist\bin\d3d9.dll',
    'dist\bin\dxvk_d3d9.dll',
    'dist\bin\openvr_api.dll',
    'dist\bin\phonon.dll',
    'dist\optional\dxvk-2.7.1\dxvk_d3d9.dll',
    'LICENSE',
    'THIRD_PARTY_LICENSES.md',
    'InfraVR\sdk\LICENSE.txt',
    'InfraVR\sdk\thirdpartylegalnotices.txt',
    'thirdparty\steamaudio\LICENSE',
    'thirdparty\steamaudio\THIRDPARTY.md'
)
foreach ($relReq in $requiredFiles) {
    $fullReq = Join-Path $repoRoot $relReq
    if (-not (Test-Path -LiteralPath $fullReq)) {
        Write-Host "[ERROR] Required release file is missing: $relReq"
        exit 1
    }
}

# Verify dist\bin\d3d9.dll is an up-to-date Release build matching InfraVR\core\version.h
$d3d9Path = Join-Path $repoRoot 'dist\bin\d3d9.dll'
$vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($d3d9Path)
if ($vi.ProductName -ne 'INFRA VR Mod') {
    Write-Host "[ERROR] dist\bin\d3d9.dll has unexpected ProductName '$($vi.ProductName)' (expected 'INFRA VR Mod')."
    exit 1
}
if ($vi.IsDebug) {
    Write-Host '[ERROR] dist\bin\d3d9.dll is a Debug build! Rebuild Release|Win32 via build.bat before packaging.'
    exit 1
}
if ($vi.FileMajorPart -ne $verMaj -or $vi.FileMinorPart -ne $verMin -or $vi.FileBuildPart -ne $verPat) {
    Write-Host "[ERROR] dist\bin\d3d9.dll version ($($vi.FileMajorPart).$($vi.FileMinorPart).$($vi.FileBuildPart)) does not match InfraVR\core\version.h ($verMaj.$verMin.$verPat). Rebuild Release|Win32 first."
    exit 1
}
$releaseD3d9 = Join-Path $repoRoot 'Release\d3d9.dll'
if (Test-Path -LiteralPath $releaseD3d9) {
    $distHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $d3d9Path).Hash
    $relHash  = (Get-FileHash -Algorithm SHA256 -LiteralPath $releaseD3d9).Hash
    if ($distHash -ne $relHash) {
        Write-Host '[ERROR] dist\bin\d3d9.dll does not match Release\d3d9.dll (stale staged binary). Run build.bat to re-stage before packaging.'
        exit 1
    }
}

Write-Host '============================================================'
Write-Host " Packaging INFRA VR Release: $zipName"
Write-Host '============================================================'

if (Test-Path -LiteralPath $stageDir) {
    Remove-Item -LiteralPath $stageDir -Recurse -Force
}
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}

function Copy-StageFile {
    param(
        [string]$SrcRel,
        [string]$DstRel
    )
    $src = Join-Path $repoRoot $SrcRel
    $dst = Join-Path $stageDir $DstRel
    if (-not (Test-Path -LiteralPath $src)) {
        throw "Missing required source file: $SrcRel"
    }
    $parent = Split-Path -Parent $dst
    if ($parent) {
        [void][System.IO.Directory]::CreateDirectory($parent)
    }
    Copy-Item -LiteralPath $src -Destination $dst -Force
}

function Copy-StageGlob {
    param(
        [string]$SrcDirRel,
        [string]$Filter,
        [string]$DstDirRel
    )
    $srcDir = Join-Path $repoRoot $SrcDirRel
    $dstDir = Join-Path $stageDir $DstDirRel
    if (-not (Test-Path -LiteralPath $srcDir)) {
        throw "Missing required source directory: $SrcDirRel"
    }
    [void][System.IO.Directory]::CreateDirectory($dstDir)
    $items = @(Get-ChildItem -LiteralPath $srcDir -Filter $Filter -File)
    if ($items.Count -eq 0) {
        throw "No files matched '$Filter' under $SrcDirRel"
    }
    foreach ($it in $items) {
        Copy-Item -LiteralPath $it.FullName -Destination (Join-Path $dstDir $it.Name) -Force
    }
}

try {
    $stageDirs = @(
        'bin',
        'optional\dxvk-2.7.1',
        'VR\SteamVRActionManifest',
        'infra\materials\vr',
        'infra\materials\models\characters',
        'infra\models\vr',
        'infra\vgui\fonts',
        'infra\resource'
    )
    foreach ($d in $stageDirs) {
        [void][System.IO.Directory]::CreateDirectory((Join-Path $stageDir $d))
    }

    # Explicit allowlist staging (never packages local logs, .trial_*, or personal config tweaks)
    Copy-StageFile 'dist\install_vr.bat' 'install_vr.bat'
    Copy-StageFile 'dist\uninstall_vr.bat' 'uninstall_vr.bat'
    Copy-StageFile 'dist\start_infra_vr.bat' 'start_infra_vr.bat'

    Copy-StageFile 'dist\bin\d3d9.dll' 'bin\d3d9.dll'
    Copy-StageFile 'dist\bin\dxvk_d3d9.dll' 'bin\dxvk_d3d9.dll'
    Copy-StageFile 'dist\bin\openvr_api.dll' 'bin\openvr_api.dll'
    Copy-StageFile 'dist\bin\phonon.dll' 'bin\phonon.dll'
    Copy-StageFile 'dist\optional\dxvk-2.7.1\dxvk_d3d9.dll' 'optional\dxvk-2.7.1\dxvk_d3d9.dll'

    Copy-StageFile 'dist\VR\infra_vr_setup.ps1' 'VR\infra_vr_setup.ps1'
    Copy-StageFile 'dist\VR\config.txt' 'VR\config.txt'
    Copy-StageFile 'dist\VR\controller_profiles.txt' 'VR\controller_profiles.txt'
    Copy-StageFile 'dist\VR\manifest.vrmanifest' 'VR\manifest.vrmanifest'
    Copy-StageGlob 'dist\VR' 'startup_*.png' 'VR'
    Copy-StageGlob 'dist\VR' 'startup_*.jpg' 'VR'
    foreach ($manifestJson in @(
        'action_manifest.json',
        'bindings_oculus_touch.json',
        'bindings_knuckles.json',
        'bindings_vive_controller.json',
        'bindings_vive_cosmos_controller.json',
        'bindings_holographic_controller.json',
        'bindings_hpmotioncontroller.json'
    )) {
        Copy-StageFile "dist\VR\SteamVRActionManifest\$manifestJson" "VR\SteamVRActionManifest\$manifestJson"
    }

    Copy-StageGlob 'dist\infra\materials\vr' '*.vmt' 'infra\materials\vr'
    Copy-StageGlob 'dist\infra\materials\vr' '*.vtf' 'infra\materials\vr'
    Copy-StageFile 'dist\infra\materials\models\characters\player_hands.vmt' 'infra\materials\models\characters\player_hands.vmt'
    Copy-StageGlob 'dist\infra\models\vr' '*.mdl' 'infra\models\vr'
    Copy-StageGlob 'dist\infra\models\vr' '*.vvd' 'infra\models\vr'
    Copy-StageGlob 'dist\infra\models\vr' '*.dx90.vtx' 'infra\models\vr'
    Copy-StageFile 'dist\infra\vgui\fonts\INFRAicons.vfont' 'infra\vgui\fonts\INFRAicons.vfont'
    Copy-StageFile 'dist\infra\resource\CameraScheme.res' 'infra\resource\CameraScheme.res'
    Copy-StageFile 'dist\infra\resource\MenuScheme.res' 'infra\resource\MenuScheme.res'

    Copy-StageFile 'README.md' 'README.md'
    if (Test-Path -LiteralPath (Join-Path $repoRoot 'CHANGELOG.md')) {
        Copy-StageFile 'CHANGELOG.md' 'CHANGELOG.md'
    }
    Copy-StageFile 'LICENSE' 'LICENSE.txt'
    Copy-StageFile 'THIRD_PARTY_LICENSES.md' 'THIRD_PARTY_LICENSES.md'
    Copy-StageFile 'InfraVR\sdk\LICENSE.txt' 'SOURCE_SDK_LICENSE.txt'
    Copy-StageFile 'InfraVR\sdk\thirdpartylegalnotices.txt' 'thirdpartylegalnotices.txt'
    Copy-StageFile 'thirdparty\steamaudio\LICENSE' 'STEAM_AUDIO_APACHE_2.0_LICENSE.txt'
    Copy-StageFile 'thirdparty\steamaudio\THIRDPARTY.md' 'STEAM_AUDIO_THIRDPARTY_LICENSES.txt'

    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zipTmp = "$zipPath.$runTag.tmp"
    if (Test-Path -LiteralPath $zipTmp) {
        Remove-Item -LiteralPath $zipTmp -Force -ErrorAction SilentlyContinue
    }
    try {
        $zip = [System.IO.Compression.ZipFile]::Open($zipTmp, [System.IO.Compression.ZipArchiveMode]::Create)
        try {
            $stagePrefix = $stageDir.TrimEnd('\', '/') + [System.IO.Path]::DirectorySeparatorChar
            foreach ($f in (Get-ChildItem -LiteralPath $stageDir -Recurse -File | Sort-Object FullName)) {
                $rel = $f.FullName.Substring($stagePrefix.Length).Replace('\', '/')
                [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                    $zip,
                    $f.FullName,
                    $rel,
                    [System.IO.Compression.CompressionLevel]::Optimal
                ) | Out-Null
            }
        } finally {
            $zip.Dispose()
        }
        Move-Item -LiteralPath $zipTmp -Destination $zipPath -Force
    } finally {
        if (Test-Path -LiteralPath $zipTmp) {
            Remove-Item -LiteralPath $zipTmp -Force -ErrorAction SilentlyContinue
        }
    }
} catch {
    Write-Host "[ERROR] Failed to create ${zipName}: $($_.Exception.Message)"
    exit 1
} finally {
    if (Test-Path -LiteralPath $stageDir) {
        Remove-Item -LiteralPath $stageDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host "[OK] Created release package: $zipPath"
Write-Host '     Upload this file to your GitHub Release!'
exit 0
