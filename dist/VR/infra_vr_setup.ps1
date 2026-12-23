<#
.SYNOPSIS
    Installer, launcher, and uninstaller for INFRA VR Mod.
    Invoked by install_vr.bat, start_infra_vr.bat, and uninstall_vr.bat.
#>
$ErrorActionPreference = 'Stop'

if ($args.Count -lt 1 -or $args[0] -notin @('install', 'start', 'uninstall')) {
    Write-Host '[INFRA VR] Use install_vr.bat, start_infra_vr.bat, or uninstall_vr.bat.'
    exit 1
}

$Action = [string]$args[0]
$ScriptDir = Split-Path -Parent $PSScriptRoot
if ($ScriptDir.Length -gt 3) { $ScriptDir = $ScriptDir.TrimEnd('\') }

$Silent = $false; $NoPause = $false; $DryRun = $false; $ShowHelp = $false
for ($i = 1; $i -lt $args.Count; $i++) {
    switch ([string]$args[$i]) {
        '--silent'   { $Silent = $true; $NoPause = $true }
        '--no-pause' { $NoPause = $true }
        '--dry-run'  { if ($Action -ne 'start') { Write-Host '[ERROR] Unknown option.'; exit 1 }; $DryRun = $true; $NoPause = $true }
        { $_ -in '--help', '-h', '/?' } { $ShowHelp = $true }
        default      { Write-Host '[ERROR] Unknown or invalid option. Use --help.'; exit 1 }
    }
}

if ($ShowHelp) {
    $name = @{ install = 'install_vr.bat'; start = 'start_infra_vr.bat'; uninstall = 'uninstall_vr.bat' }[$Action]
    Write-Host "Usage: $name [--silent] [--no-pause]$(if ($Action -eq 'start') { ' [--dry-run]' }) [--help]"
    exit 0
}

function Wait-IfNeeded { if (-not $NoPause -and -not [Console]::IsInputRedirected) { [void](Read-Host "`nPress Enter to close") } }
function Fail([string]$Msg) { Write-Host "[ERROR] $Msg"; Wait-IfNeeded; exit 1 }
function Ensure-Dir([string]$Dir) { [void][System.IO.Directory]::CreateDirectory($Dir) }
function Get-Sha256Upper([string]$Path) {
    if (-not [System.IO.File]::Exists($Path)) { return $null }
    return (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToUpperInvariant()
}
function Files-Equal([string]$A, [string]$B) {
    if (-not [System.IO.File]::Exists($A) -or -not [System.IO.File]::Exists($B)) { return $false }
    if ((New-Object System.IO.FileInfo($A)).Length -ne (New-Object System.IO.FileInfo($B)).Length) { return $false }
    return (Get-Sha256Upper $A) -eq (Get-Sha256Upper $B)
}
function File-ContainsAscii([string]$Path, [string]$Needle) {
    if (-not [System.IO.File]::Exists($Path)) { return $false }
    try {
        $len = (New-Object System.IO.FileInfo($Path)).Length
        if ($len -le 0 -or $len -gt 16777216) { return $false }
        $bytes = [System.IO.File]::ReadAllBytes($Path)
        $text = [System.Text.Encoding]::ASCII.GetString($bytes)
        return $text.Contains($Needle)
    } catch { return $false }
}
$LegacyV01D3d9Hash = '1880C036D58DFC0B27D4A6E2AE483E13EE6A596BF2AA989556E464DEF9298A66'
function Is-VrDll([string]$Path) {
    if (-not [System.IO.File]::Exists($Path)) { return $false }
    try {
        $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
        if ($vi.ProductName -eq 'INFRA VR Mod' -or $vi.FileDescription -like 'INFRA VR*') { return $true }
    } catch { }
    if (Files-Equal $Path (Join-Path $ScriptDir 'bin\d3d9.dll')) { return $true }
    if ((Get-Sha256Upper $Path) -eq $LegacyV01D3d9Hash) { return $true }
    return File-ContainsAscii $Path 'MenuOverlayKey'
}
function Get-Stamp {
    $src = Join-Path $ScriptDir 'bin\d3d9.dll'
    if (-not [System.IO.File]::Exists($src)) { Fail 'bin\d3d9.dll is missing from the release folder.' }
    return ([System.Diagnostics.FileVersionInfo]::GetVersionInfo($src).FileVersion + '|' + (Get-Sha256Upper $src))
}
function Remove-Safe([string]$Path) {
    if ([System.IO.File]::Exists($Path)) {
        [System.IO.File]::SetAttributes($Path, [System.IO.FileAttributes]::Normal)
        Remove-Item -LiteralPath $Path -Force
    }
}
function Remove-EmptyDir([string]$Dir) {
    if ([System.IO.Directory]::Exists($Dir)) {
        try {
            if (@(Get-ChildItem -LiteralPath $Dir -Force -ErrorAction Stop).Count -eq 0) {
                Remove-Item -LiteralPath $Dir -Force -ErrorAction SilentlyContinue
            }
        } catch { }
    }
}
function Test-MatchesKnownMod([string]$Path, [string[]]$KnownModFiles = @(), [string[]]$KnownModHashes = @(), [switch]$IsD3d9) {
    if (-not [System.IO.File]::Exists($Path)) { return $false }
    if ($IsD3d9) { return Is-VrDll $Path }
    foreach ($known in $KnownModFiles) {
        if ($known -and (Files-Equal $Path $known)) { return $true }
    }
    if ($KnownModHashes.Count -gt 0) {
        $h = Get-Sha256Upper $Path
        if ($h -and ($KnownModHashes -contains $h)) { return $true }
    }
    return $false
}
function Install-File([string]$Src, [string]$Dst, [string]$Bak = $null, [switch]$IsD3d9, [string[]]$KnownModFiles = @(), [string[]]$KnownModHashes = @()) {
    if (-not [System.IO.File]::Exists($Src)) { return }
    Ensure-Dir (Split-Path -Parent $Dst)
    $allKnownFiles = @($Src) + $KnownModFiles
    if ($Bak -and [System.IO.File]::Exists($Bak)) {
        # Discard bogus backups created when an older v0.1.0 mod file was mistaken for a vanilla game file.
        if (Test-MatchesKnownMod $Bak $allKnownFiles $KnownModHashes -IsD3d9:$IsD3d9) {
            Remove-Safe $Bak
        }
    }
    if ($Bak -and [System.IO.File]::Exists($Dst) -and -not [System.IO.File]::Exists($Bak)) {
        $isMod = Test-MatchesKnownMod $Dst $allKnownFiles $KnownModHashes -IsD3d9:$IsD3d9
        if (-not $isMod) { Copy-Item -LiteralPath $Dst -Destination $Bak -Force }
    }
    if ([System.IO.File]::Exists($Dst)) { [System.IO.File]::SetAttributes($Dst, [System.IO.FileAttributes]::Normal) }
    Copy-Item -LiteralPath $Src -Destination $Dst -Force
}
function Restore-File([string]$Dst, [string]$Bak, [string[]]$Shipped = @(), [string[]]$KnownModHashes = @(), [switch]$IsD3d9) {
    $exists = [System.IO.File]::Exists($Dst)
    $isMod = if ($exists) { Test-MatchesKnownMod $Dst $Shipped $KnownModHashes -IsD3d9:$IsD3d9 } else { $false }
    if ([System.IO.File]::Exists($Bak)) {
        if (Test-MatchesKnownMod $Bak $Shipped $KnownModHashes -IsD3d9:$IsD3d9) {
            Remove-Safe $Bak
            if ($isMod) { Remove-Safe $Dst }
            return
        }
        if ($IsD3d9 -and $exists -and -not $isMod) {
            Write-Host " [WARN] Keeping non-VR $(Split-Path -Leaf $Dst) (backup kept at $Bak)."
            return
        }
        if ($exists) { [System.IO.File]::SetAttributes($Dst, [System.IO.FileAttributes]::Normal) }
        Move-Item -LiteralPath $Bak -Destination $Dst -Force
    } elseif ($isMod) {
        Remove-Safe $Dst
    }
}

function Test-InfraDir([string]$Raw) {
    if ([string]::IsNullOrWhiteSpace($Raw)) { return $null }
    $p = $Raw.Trim().Replace('"', '').Replace('/', '\')
    while ($p.Length -gt 3 -and $p.EndsWith('\')) { $p = $p.Substring(0, $p.Length - 1) }
    try { if ([System.IO.File]::Exists((Join-Path $p 'infra.exe'))) { return $p } } catch { }
    return $null
}

function Find-InfraDir {
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($env:INFRA_DIR) { $candidates.Add($env:INFRA_DIR) }
    $candidates.Add($ScriptDir)
    $parent = Split-Path -Parent $ScriptDir; if ($parent) { $candidates.Add($parent) }
    $cache = Join-Path $ScriptDir '.infra_path.txt'
    if ([System.IO.File]::Exists($cache)) { foreach ($l in [System.IO.File]::ReadAllLines($cache)) { $candidates.Add($l) } }
    $candidates.Add('C:\Program Files (x86)\Steam\steamapps\common\infra')

    foreach ($reg in @(
        @('HKCU:\Software\Valve\Steam', 'SteamPath'),
        @('HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'InstallPath'),
        @('HKLM:\SOFTWARE\Valve\Steam', 'InstallPath')
    )) {
        try {
            $root = (Get-ItemProperty -LiteralPath $reg[0] -Name $reg[1] -ErrorAction Stop).($reg[1])
            $candidates.Add((Join-Path $root 'steamapps\common\infra'))
            foreach ($vdfRel in @('steamapps\libraryfolders.vdf', 'config\libraryfolders.vdf')) {
                $vdf = Join-Path $root $vdfRel
                if ([System.IO.File]::Exists($vdf)) {
                    foreach ($ln in [System.IO.File]::ReadAllLines($vdf)) {
                        if ($ln -match '^\s*"path"\s+"([^"]+)"') { $candidates.Add((Join-Path ($Matches[1].Replace('\\', '\')) 'steamapps\common\infra')) }
                    }
                }
            }
        } catch { }
    }

    foreach ($c in $candidates) { $hit = Test-InfraDir $c; if ($hit) { return $hit } }
    if ($Silent) { Fail 'Could not auto-detect INFRA installation folder.' }
    $manual = Read-Host 'Please enter the full path to your INFRA folder (containing infra.exe)'
    $hit = Test-InfraDir $manual
    if (-not $hit) { Fail "infra.exe not found in `"$manual`"." }
    return $hit
}

$GameOverrides = @(
    @('infra\materials\models\characters\player_hands.vmt', 'infra\materials\models\characters\player_hands.vmt', @('9D5291AB332329F1BAE2D006FA8708105C17FDFCD9F32B1532ACB025A7AEEC4E')),
    @('infra\vgui\fonts\INFRAicons.vfont',                  'infra\vgui\fonts\INFRAicons.vfont',                  @('ED9B88075775FE7901E68DD325522B06E6E9978C8D2092DE1F2E744FE09E71F1')),
    @('infra\vgui\fonts\INFRAicons.vfont',                  'platform\vgui\fonts\INFRAicons.vfont',               @('ED9B88075775FE7901E68DD325522B06E6E9978C8D2092DE1F2E744FE09E71F1')),
    @('infra\resource\CameraScheme.res',                    'infra\resource\CameraScheme.res',                    @('AAE99F9821E11F9F78464A4B14AE6648D4819BEC1A5D6716FB18AFA3607B0490')),
    @('infra\resource\MenuScheme.res',                      'infra\resource\MenuScheme.res',                      @('13CB0B9D8AA7ED015EDD544726BEAA34BF2CE1B6AFAF8FF93B7C59F068E99623'))
)

# Hash-verified v0.1.0 files removed in v0.2.0 (DSOAL HRTF, legacy VGUI texture overrides, root phonon.dll, VR\bin\d3d9.dll).
$LegacyV01HashFiles = @(
    @('dsound.dll',                              @('559EF4AC6526F52D2A160DA497BB6653A488C2E7CB2E35BCD3B9ABD8A02C3312')),
    @('dsoal-aldrv.dll',                         @('DB5EDF7F39860727B8DA3B3BEB97DC1B636C4BA48568B988F6C124AEDD6A6BA0')),
    @('alsoft.ini',                              @('F36ACB41DBEF0628FE9DCBD808A0DA383EAB32165145BFFC0F03576DB47BFEB1')),
    @('phonon.dll',                              @('3E7264B8AE3186B676DF95BA107681745E779BDB830335A95A48BDCC6E2BD0A2')),
    @('infra\materials\vgui\black.vtf',          @('1D0CB4C0774B668E599DA176401CD4DF0611130C7A496911F28242108EB45A13')),
    @('infra\materials\vgui\white.vmt',          @('1A176AD0CF07F70C922BB5DC1CEF5BE9A2ED0AD169C571EEAF2393558392D418')),
    @('infra\materials\vgui\white.vtf',          @('E20267C3991683A8648D99E4783E49E1705DC9754D55FEEA065D72C20E3E6B2A')),
    @('infra\materials\vgui\white_additive.vmt', @('F2C605CB3289C7DA46DCCE6EA64223DC94B69913687C261111B91069DBEBDF44')),
    @('infra\materials\vgui\white_additive.vtf', @('E20267C3991683A8648D99E4783E49E1705DC9754D55FEEA065D72C20E3E6B2A'))
)

function Remove-LegacyV01Artifacts([string]$InfraDir) {
    $currentPhonon = Join-Path $ScriptDir 'bin\phonon.dll'
    foreach ($entry in $LegacyV01HashFiles) {
        $p = Join-Path $InfraDir $entry[0]
        if (-not [System.IO.File]::Exists($p)) { continue }
        $extraFiles = if ($entry[0] -eq 'phonon.dll') { @($currentPhonon) } else { @() }
        if (Test-MatchesKnownMod $p $extraFiles $entry[1]) {
            Remove-Safe $p
        }
    }
    $legacyVrBinDll = Join-Path $InfraDir 'VR\bin\d3d9.dll'
    if (Is-VrDll $legacyVrBinDll) { Remove-Safe $legacyVrBinDll }
    Remove-EmptyDir (Join-Path $InfraDir 'VR\bin')
    Remove-EmptyDir (Join-Path $InfraDir 'infra\materials\vgui')
}

function Invoke-Install([string]$InfraDir) {
    foreach ($req in @('bin\d3d9.dll', 'bin\openvr_api.dll')) {
        if (-not [System.IO.File]::Exists((Join-Path $ScriptDir $req))) { Fail "$req is missing." }
    }
    if ($ScriptDir -ieq $InfraDir) {
        Fail 'Release files are extracted directly inside your INFRA game folder. Extract the ZIP to a separate folder and run install_vr.bat from there.'
    }

    Write-Host "Installing INFRA VR Mod into: $InfraDir"
    $running = @(Get-Process -Name 'infra', 'NvRemixBridge' -ErrorAction SilentlyContinue)
    if ($running.Count -gt 0) {
        if (-not $Silent -and ((Read-Host 'INFRA is running. Close it now? [Y/n]') -match '^(?i)n')) { Fail 'Please close INFRA first.' }
        $running | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Milliseconds 300
    }

    $hasInfraBin = [System.IO.Directory]::Exists((Join-Path $InfraDir 'infra\bin'))
    Install-File (Join-Path $ScriptDir 'bin\d3d9.dll') (Join-Path $InfraDir 'bin\d3d9.dll') (Join-Path $InfraDir 'bin\d3d9.dll.bak') -IsD3d9
    if ($hasInfraBin) {
        Install-File (Join-Path $ScriptDir 'bin\d3d9.dll') (Join-Path $InfraDir 'infra\bin\d3d9.dll') (Join-Path $InfraDir 'infra\bin\d3d9.dll.vr_bak') -IsD3d9
    }
    Install-File (Join-Path $ScriptDir 'bin\openvr_api.dll') (Join-Path $InfraDir 'bin\openvr_api.dll')
    Install-File (Join-Path $ScriptDir 'bin\phonon.dll')     (Join-Path $InfraDir 'bin\phonon.dll')

    $dxvkMain = Join-Path $ScriptDir 'bin\dxvk_d3d9.dll'
    $dxvk271  = Join-Path $ScriptDir 'optional\dxvk-2.7.1\dxvk_d3d9.dll'
    $dxvkShips = @($dxvkMain, $dxvk271)
    $dxvkSrc = if (Files-Equal (Join-Path $InfraDir 'bin\dxvk_d3d9.dll') $dxvk271) { $dxvk271 } else { $dxvkMain }
    Install-File $dxvkSrc (Join-Path $InfraDir 'bin\dxvk_d3d9.dll') (Join-Path $InfraDir 'bin\dxvk_d3d9.dll.vr_bak') -KnownModFiles $dxvkShips
    if ($hasInfraBin) {
        Install-File $dxvkSrc (Join-Path $InfraDir 'infra\bin\dxvk_d3d9.dll') (Join-Path $InfraDir 'infra\bin\dxvk_d3d9.dll.vr_bak') -KnownModFiles $dxvkShips
    }

    $videoTxt = Join-Path $InfraDir 'infra\cfg\video.txt'
    if ([System.IO.File]::Exists($videoTxt) -and -not [System.IO.File]::Exists("$videoTxt.vr_bak")) {
        Copy-Item -LiteralPath $videoTxt -Destination "$videoTxt.vr_bak" -Force
    }

    $vrDir = Join-Path $InfraDir 'VR'
    Ensure-Dir (Join-Path $vrDir 'SteamVRActionManifest')
    if (-not [System.IO.File]::Exists((Join-Path $vrDir 'config.txt'))) {
        Copy-Item -LiteralPath (Join-Path $ScriptDir 'VR\config.txt') -Destination (Join-Path $vrDir 'config.txt') -Force
    }
    foreach ($f in @('VR\controller_profiles.txt', 'VR\manifest.vrmanifest')) {
        Install-File (Join-Path $ScriptDir $f) (Join-Path $InfraDir $f)
    }
    foreach ($dirSpec in @(
        @('VR', 'VR', 'startup_*.*'),
        @('VR\SteamVRActionManifest', 'VR\SteamVRActionManifest', '*'),
        @('infra\materials\vr', 'infra\materials\vr', '*'),
        @('infra\models\vr', 'infra\models\vr', '*')
    )) {
        $srcDir = Join-Path $ScriptDir $dirSpec[0]
        if ([System.IO.Directory]::Exists($srcDir)) {
            $dstDir = Join-Path $InfraDir $dirSpec[1]; Ensure-Dir $dstDir
            foreach ($f in (Get-ChildItem -LiteralPath $srcDir -Filter $dirSpec[2] -File)) {
                Copy-Item -LiteralPath $f.FullName -Destination (Join-Path $dstDir $f.Name) -Force
            }
        }
    }

    foreach ($ov in $GameOverrides) {
        Install-File (Join-Path $ScriptDir $ov[0]) (Join-Path $InfraDir $ov[1]) ((Join-Path $InfraDir $ov[1]) + '.vr_bak') -KnownModHashes $ov[2]
    }
    Install-File (Join-Path $ScriptDir 'infra\materials\models\characters\player_hands.vmt') `
                 (Join-Path $InfraDir 'infra\custom\infra_vr\materials\models\characters\player_hands.vmt')
    Remove-LegacyV01Artifacts $InfraDir

    $utf8 = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText((Join-Path $vrDir '.infra_vr_version'), (Get-Stamp), $utf8)
    [System.IO.File]::WriteAllText((Join-Path $ScriptDir '.infra_path.txt'), $InfraDir, $utf8)
    Write-Host '[OK] INFRA VR Mod installed successfully!'
}

function Invoke-Start([string]$InfraDir) {
    $stampFile = Join-Path $InfraDir 'VR\.infra_vr_version'
    $hasInfraBin = [System.IO.Directory]::Exists((Join-Path $InfraDir 'infra\bin'))
    $d3d9Mismatch = (-not (Files-Equal (Join-Path $InfraDir 'bin\d3d9.dll') (Join-Path $ScriptDir 'bin\d3d9.dll'))) -or
                    ($hasInfraBin -and -not (Files-Equal (Join-Path $InfraDir 'infra\bin\d3d9.dll') (Join-Path $ScriptDir 'bin\d3d9.dll')))
    $missingCoreDll = (-not [System.IO.File]::Exists((Join-Path $InfraDir 'bin\openvr_api.dll'))) -or
                      ([System.IO.File]::Exists((Join-Path $ScriptDir 'bin\phonon.dll')) -and -not [System.IO.File]::Exists((Join-Path $InfraDir 'bin\phonon.dll')))
    $dxvkDesync = $hasInfraBin -and
                  -not (Files-Equal (Join-Path $InfraDir 'bin\dxvk_d3d9.dll') (Join-Path $InfraDir 'infra\bin\dxvk_d3d9.dll'))
    $needsInstall = $d3d9Mismatch -or
                    $missingCoreDll -or
                    (-not [System.IO.File]::Exists($stampFile)) -or
                    ([System.IO.File]::ReadAllText($stampFile).Trim() -ne (Get-Stamp)) -or
                    $dxvkDesync
    if ($needsInstall) {
        if ($DryRun) { Write-Host '[DRY-RUN] Would run install_vr.bat' }
        else { $saved = $NoPause; $NoPause = $true; Invoke-Install $InfraDir; $NoPause = $saved }
    }

    if ($DryRun) { Write-Host '[1/2] [DRY-RUN] Skipping SteamVR launch.' }
    elseif (-not (Get-Process -Name 'vrserver' -ErrorAction SilentlyContinue)) {
        Write-Host '[1/2] Starting SteamVR...'
        Start-Process 'steam://run/250820'
        for ($i = 0; $i -lt 15 -and -not (Get-Process -Name 'vrserver' -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Seconds 1 }
    }

    $w = 1280; $h = 720
    $cfg = Join-Path $InfraDir 'VR\config.txt'
    if ([System.IO.File]::Exists($cfg)) {
        foreach ($ln in [System.IO.File]::ReadAllLines($cfg)) {
            $c = ($ln -split '#', 2)[0].Trim(); $eq = $c.IndexOf('='); if ($eq -le 0) { continue }
            $k = $c.Substring(0, $eq).Trim().ToLowerInvariant(); $v = $c.Substring($eq + 1).Trim()
            if ($k -eq 'desktopwindowwidth' -and $v -match '^[+-]?[0-9]+$') { $n = 0; if ([int]::TryParse($v, [ref]$n)) { $w = [Math]::Min(3840, [Math]::Max(640, $n)) } }
            elseif ($k -eq 'desktopwindowheight' -and $v -match '^[+-]?[0-9]+$') { $n = 0; if ([int]::TryParse($v, [ref]$n)) { $h = [Math]::Min(2160, [Math]::Max(480, $n)) } }
        }
    }
    $launchArgs = "-steam -game infra -windowed -w $w -h $h -nojoy -novid +windows_speaker_config 0 +snd_surround_speakers 0 +snd_legacy_surround 0"
    if ($DryRun) {
        Write-Host "[2/2] [DRY-RUN] Would launch infra.exe $launchArgs"
        return
    }
    Write-Host "[2/2] Launching INFRA in VR Mode (${w}x${h} Windowed)..."
    Start-Process -FilePath (Join-Path $InfraDir 'infra.exe') -WorkingDirectory $InfraDir -ArgumentList $launchArgs
}

function Invoke-Uninstall([string]$InfraDir) {
    if (Get-Process -Name 'infra', 'NvRemixBridge' -ErrorAction SilentlyContinue) {
        Fail 'INFRA is currently running. Please close INFRA before uninstalling.'
    }
    Write-Host "Uninstalling INFRA VR Mod from: $InfraDir"

    $dxvkShips = @((Join-Path $ScriptDir 'bin\dxvk_d3d9.dll'), (Join-Path $ScriptDir 'optional\dxvk-2.7.1\dxvk_d3d9.dll'))
    Restore-File (Join-Path $InfraDir 'bin\d3d9.dll')            (Join-Path $InfraDir 'bin\d3d9.dll.bak')             -IsD3d9
    Restore-File (Join-Path $InfraDir 'infra\bin\d3d9.dll')      (Join-Path $InfraDir 'infra\bin\d3d9.dll.vr_bak')    -IsD3d9
    Restore-File (Join-Path $InfraDir 'bin\dxvk_d3d9.dll')       (Join-Path $InfraDir 'bin\dxvk_d3d9.dll.vr_bak')     $dxvkShips
    Restore-File (Join-Path $InfraDir 'infra\bin\dxvk_d3d9.dll') (Join-Path $InfraDir 'infra\bin\dxvk_d3d9.dll.vr_bak') $dxvkShips
    Restore-File (Join-Path $InfraDir 'infra\cfg\video.txt')     (Join-Path $InfraDir 'infra\cfg\video.txt.vr_bak')
    foreach ($ov in $GameOverrides) {
        Restore-File (Join-Path $InfraDir $ov[1]) ((Join-Path $InfraDir $ov[1]) + '.vr_bak') @((Join-Path $ScriptDir $ov[0])) $ov[2]
    }
    Remove-LegacyV01Artifacts $InfraDir

    foreach ($dir in @('infra\materials\vr', 'infra\models\vr', 'infra\custom\infra_vr', 'VR\SteamVRActionManifest')) {
        $p = Join-Path $InfraDir $dir
        if ([System.IO.Directory]::Exists($p)) { Remove-Item -LiteralPath $p -Recurse -Force }
    }
    foreach ($f in @('bin\openvr_api.dll', 'bin\phonon.dll', 'infra\vr_vprof.log',
                     'VR\controller_profiles.txt', 'VR\manifest.vrmanifest', 'VR\.infra_vr_version',
                     'VR\infra_vr.log', 'VR\infra_vr_error.log', 'VR\infra_vr_crash.log',
                     'VR\finger_debug.txt', 'VR\spatial_audio.log')) {
        Remove-Safe (Join-Path $InfraDir $f)
    }
    $vrDir = Join-Path $InfraDir 'VR'
    if ([System.IO.Directory]::Exists($vrDir)) {
        foreach ($pat in @('startup_*.*', 'profile_*.txt')) {
            foreach ($f in (Get-ChildItem -LiteralPath $vrDir -Filter $pat -File -ErrorAction SilentlyContinue)) { Remove-Safe $f.FullName }
        }
    }
    Remove-Safe (Join-Path $ScriptDir '.infra_path.txt')
    Write-Host '[OK] INFRA VR Mod removed. (Your VR\config.txt settings were kept.)'
}

$infraDir = Find-InfraDir
switch ($Action) {
    'install'   { Invoke-Install $infraDir; Wait-IfNeeded }
    'start'     { Invoke-Start $infraDir }
    'uninstall' { Invoke-Uninstall $infraDir; Wait-IfNeeded }
}
exit 0
