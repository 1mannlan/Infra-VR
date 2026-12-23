<#
.SYNOPSIS
    Downloads and SHA-256 verifies external dependencies (Stock-DXVK v3.1.1/v2.7.1, Steam Audio v4.8.1, OpenVR v2.15.6).
.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\fetch_deps.ps1
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\fetch_deps.ps1 -CheckOnly
#>
[CmdletBinding()]
param([switch]$CheckOnly, [switch]$Force)
$ErrorActionPreference = 'Stop'

$RepoRoot = Split-Path -Parent $PSScriptRoot
$CacheDir = Join-Path $RepoRoot '_deps_cache'

function Test-Sha([string]$Path, [string]$Expected) {
    if (-not [System.IO.File]::Exists($Path)) { return $false }
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash -eq $Expected.ToUpperInvariant()
}

function Fetch-Verified([string]$Url, [string]$Dest, [string]$Sha) {
    if ($Url -notmatch '^https://') { throw "Refusing non-HTTPS URL: $Url" }
    $curl = Join-Path $env:SystemRoot 'System32\curl.exe'
    [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $Dest))
    $part = "$Dest.$PID.part"
    try {
        for ($n = 1; $n -le 3; $n++) {
            Write-Host "[DL] $Url (attempt $n/3)..."
            & $curl --proto '=https' --proto-redir '=https' --tlsv1.2 --connect-timeout 30 --max-time 300 -fsSL -g -o $part -- $Url
            if ($LASTEXITCODE -eq 0 -and (Test-Sha $part $Sha)) {
                Move-Item -LiteralPath $part -Destination $Dest -Force
                return
            }
            if ($n -lt 3) { Start-Sleep -Seconds (2 * $n) }
        }
        throw "Download or SHA-256 check failed for $Url (expected $Sha)"
    } finally {
        if ([System.IO.File]::Exists($part)) { Remove-Item -LiteralPath $part -Force -ErrorAction SilentlyContinue }
    }
}

$DxvkReleases = @(
    @{ Ver = '3.1.1'; Url = 'https://github.com/doitsujin/dxvk/releases/download/v3.1.1/dxvk-3.1.1.tar.gz'; Archive = 'dxvk-3.1.1.tar.gz'; ArchiveSha = '40565B4A724AADC4433FA4E010B4B23916D9B1F1BAEEE64E17186DB94F54E608'; Inner = 'dxvk-3.1.1/x32/d3d9.dll'; Sha = '265888C31CA78DFFA290C39CB7E50BFB02762590E41927906E46FB32F01497FA'; Dest = (Join-Path $RepoRoot 'dist\bin\dxvk_d3d9.dll') },
    @{ Ver = '2.7.1'; Url = 'https://github.com/doitsujin/dxvk/releases/download/v2.7.1/dxvk-2.7.1.tar.gz'; Archive = 'dxvk-2.7.1.tar.gz'; ArchiveSha = 'D85CE7C79F57ECD765AAA1B9E7007CB875E6FDE9F6D331DF799BCE73D513CE87'; Inner = 'dxvk-2.7.1/x32/d3d9.dll'; Sha = '00ECD422B3B12E9D3B309785F3F19431405389D80EB4A37018EBC63E2D87D900'; Dest = (Join-Path $RepoRoot 'dist\optional\dxvk-2.7.1\dxvk_d3d9.dll') }
)
$AudioUrl        = 'https://github.com/ValveSoftware/steam-audio/releases/download/v4.8.1/steamaudio_4.8.1.zip'
$AudioArchiveSha = '4A0AA5EC1176F38F0B0993A37C2259D9E86F27E22D5E24F83EC4C3CB9A1D5449'
$AudioDllSha     = '3E7264B8AE3186B676DF95BA107681745E779BDB830335A95A48BDCC6E2BD0A2'
$AudioNoticeSha  = 'A95E143E7D2466E82A28D6680C7287D9FC7D772136C323AB538A6D24472E70F0'
$AudioTpDll      = Join-Path $RepoRoot 'thirdparty\steamaudio\lib\win32\phonon.dll'
$AudioDistDll    = Join-Path $RepoRoot 'dist\bin\phonon.dll'
$AudioNotice     = Join-Path $RepoRoot 'thirdparty\steamaudio\THIRDPARTY.md'

$AllExpected = @(
    @{ Name = 'DXVK v3.1.1';                    Path = $DxvkReleases[0].Dest;                                      Sha = $DxvkReleases[0].Sha },
    @{ Name = 'DXVK v2.7.1';                    Path = $DxvkReleases[1].Dest;                                      Sha = $DxvkReleases[1].Sha },
    @{ Name = 'Steam Audio v4.8.1 DLL';         Path = $AudioTpDll;                                                Sha = $AudioDllSha },
    @{ Name = 'Steam Audio v4.8.1 dist DLL';    Path = $AudioDistDll;                                              Sha = $AudioDllSha },
    @{ Name = 'Steam Audio v4.8.1 THIRDPARTY';  Path = $AudioNotice;                                               Sha = $AudioNoticeSha },
    @{ Name = 'OpenVR v2.15.6 import library';  Path = (Join-Path $RepoRoot 'thirdparty\openvr\lib\win32\openvr_api.lib'); Sha = '9EC5921313D97EB88D7FB98371E31CC0EB73F792266F8EA4EF387031FE0D3A3D' },
    @{ Name = 'OpenVR v2.15.6 runtime DLL';     Path = (Join-Path $RepoRoot 'dist\bin\openvr_api.dll');            Sha = 'AB696E4F218A95B3E396BC310F9FE6485DF48C99C0969762083212B1E1F025A6' }
)

if ($CheckOnly) {
    $ok = $true
    foreach ($it in $AllExpected) {
        if (Test-Sha $it.Path $it.Sha) { Write-Host "[OK] $($it.Name) verified: $($it.Path)" }
        else { Write-Warning "[MISSING/MISMATCH] $($it.Name): $($it.Path)"; $ok = $false }
    }
    if (-not $ok) { exit 1 }
    exit 0
}

[void][System.IO.Directory]::CreateDirectory($CacheDir)
$tarExe = Join-Path $env:SystemRoot 'System32\tar.exe'

# 1. DXVK v3.1.1 + v2.7.1
foreach ($r in $DxvkReleases) {
    if (-not $Force -and (Test-Sha $r.Dest $r.Sha)) { Write-Host "[OK] DXVK v$($r.Ver) already verified."; continue }
    $arc = Join-Path $CacheDir $r.Archive
    if ($Force -or -not (Test-Sha $arc $r.ArchiveSha)) { Fetch-Verified $r.Url $arc $r.ArchiveSha }
    $tmp = Join-Path $CacheDir "dxvk_$($r.Ver)_$PID"
    try {
        [void][System.IO.Directory]::CreateDirectory($tmp)
        & $tarExe -xzf $arc -C $tmp $r.Inner
        $dll = Join-Path $tmp ($r.Inner -replace '/', '\')
        if ($LASTEXITCODE -ne 0 -or -not (Test-Sha $dll $r.Sha)) { throw "DXVK v$($r.Ver) extraction/SHA failed." }
        [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $r.Dest))
        Copy-Item -LiteralPath $dll -Destination $r.Dest -Force
        Write-Host "[OK] Installed DXVK v$($r.Ver) -> $($r.Dest)"
    } finally {
        if (Test-Path -LiteralPath $tmp) { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
    }
}

# 2. Steam Audio v4.8.1
if ($Force -or -not (Test-Sha $AudioTpDll $AudioDllSha) -or -not (Test-Sha $AudioDistDll $AudioDllSha) -or -not (Test-Sha $AudioNotice $AudioNoticeSha)) {
    $arc = Join-Path $CacheDir 'steamaudio_4.8.1.zip'
    if ($Force -or -not (Test-Sha $arc $AudioArchiveSha)) { Fetch-Verified $AudioUrl $arc $AudioArchiveSha }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $tmpDll = Join-Path $CacheDir "phonon_$PID.tmp"; $tmpMd = Join-Path $CacheDir "thirdparty_$PID.tmp"
    try {
        $zip = [System.IO.Compression.ZipFile]::OpenRead($arc)
        try {
            $eDll = $zip.Entries | Where-Object { ($_.FullName -replace '\\', '/') -like '*/lib/windows-x86/phonon.dll' } | Select-Object -First 1
            $eMd  = $zip.Entries | Where-Object { ($_.FullName -replace '\\', '/') -like '*/THIRDPARTY.md' } | Select-Object -First 1
            if (-not $eDll -or -not $eMd) { throw "Required entries missing from $arc" }
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($eDll, $tmpDll, $true)
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($eMd,  $tmpMd,  $true)
        } finally { $zip.Dispose() }
        if (-not (Test-Sha $tmpDll $AudioDllSha) -or -not (Test-Sha $tmpMd $AudioNoticeSha)) { throw 'Extracted Steam Audio SHA-256 mismatch.' }
        foreach ($d in @($AudioTpDll, $AudioDistDll, $AudioNotice)) { [void][System.IO.Directory]::CreateDirectory((Split-Path -Parent $d)) }
        Copy-Item -LiteralPath $tmpDll -Destination $AudioTpDll   -Force
        Copy-Item -LiteralPath $tmpDll -Destination $AudioDistDll -Force
        Copy-Item -LiteralPath $tmpMd  -Destination $AudioNotice  -Force
        Write-Host "[OK] Installed Steam Audio v4.8.1 -> $AudioTpDll, $AudioDistDll"
    } finally {
        Remove-Item -LiteralPath $tmpDll, $tmpMd -Force -ErrorAction SilentlyContinue
    }
} else {
    Write-Host '[OK] Steam Audio v4.8.1 already verified.'
}

# 3. Verify tracked OpenVR v2.15.6 files
foreach ($ov in $AllExpected[5..6]) {
    if (-not (Test-Sha $ov.Path $ov.Sha)) { throw "OpenVR verification failed: $($ov.Path)" }
    Write-Host "[OK] $($ov.Name) verified."
}
exit 0
