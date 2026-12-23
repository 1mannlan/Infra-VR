<#
.SYNOPSIS
    Generates OpenVR Action Manifest v2 (action_manifest.json) and all 6 controller binding profiles
    under dist/VR/SteamVRActionManifest/ with /actions/main (usage: single) and /actions/menu action sets.
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\gen_bindings.ps1
    powershell -ExecutionPolicy Bypass -File tools\gen_bindings.ps1 -CheckOnly
#>
[CmdletBinding()]
param(
    [switch]$CheckOnly
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent $PSScriptRoot
$manifestDir = Join-Path $repoRoot 'dist\VR\SteamVRActionManifest'
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

function Write-JsonNoBom {
    param([string]$Path, [object]$Data)
    $json = ($Data | ConvertTo-Json -Depth 16) -replace "`r?`n", "`r`n"
    [System.IO.File]::WriteAllText($Path, $json + "`r`n", $utf8NoBom)
}

function New-BaseBindingsBlock {
    return [ordered]@{
        chords = @()
        haptics = @(
            [ordered]@{ output = '/actions/base/out/vibration_left';  path = '/user/hand/left/output/haptic' },
            [ordered]@{ output = '/actions/base/out/vibration_right'; path = '/user/hand/right/output/haptic' }
        )
        poses = @(
            [ordered]@{ output = '/actions/base/in/pose_lefthand';  path = '/user/hand/left/pose/raw' },
            [ordered]@{ output = '/actions/base/in/pose_righthand'; path = '/user/hand/right/pose/raw' }
        )
        skeleton = @(
            [ordered]@{ output = '/actions/base/in/skeleton_lefthand';  path = '/user/hand/left/input/skeleton/left' },
            [ordered]@{ output = '/actions/base/in/skeleton_righthand'; path = '/user/hand/right/input/skeleton/right' }
        )
        sources = @()
    }
}

function New-BindingDocument {
    param(
        [string]$ControllerType,
        [string]$Name,
        [string]$Description,
        [array]$MainSources,
        [array]$MenuSources
    )
    return [ordered]@{
        action_manifest_version = 1
        alias_info              = @{}
        bindings                = [ordered]@{
            '/actions/base' = (New-BaseBindingsBlock)
            '/actions/main' = [ordered]@{ sources = $MainSources }
            '/actions/menu' = [ordered]@{ sources = $MenuSources }
        }
        category          = 'steamvr_input'
        controller_type   = $ControllerType
        description       = $Description
        name              = $Name
        options           = @{}
        simulated_actions = @()
    }
}

function New-ButtonSource {
    param(
        [string]$Path,
        [string]$ClickOutput,
        [System.Collections.IDictionary]$Parameters = $null
    )
    $inputs = [ordered]@{
        click = [ordered]@{ output = $ClickOutput }
    }
    $src = [ordered]@{
        inputs = $inputs
        mode   = 'button'
        path   = $Path
    }
    if ($Parameters) {
        $src['parameters'] = $Parameters
    }
    return $src
}

function New-Vector2Source {
    param(
        [string]$Path,
        [string]$Mode,
        [string]$PositionOutput,
        [string]$ClickOutput = $null,
        [System.Collections.IDictionary]$Parameters = $null
    )
    $inputs = [ordered]@{}
    if ($ClickOutput) {
        $inputs['click'] = [ordered]@{ output = $ClickOutput }
    }
    $inputs['position'] = [ordered]@{ output = $PositionOutput }
    $src = [ordered]@{
        inputs = $inputs
        mode   = $Mode
        path   = $Path
    }
    if ($Parameters) {
        $src['parameters'] = $Parameters
    }
    return $src
}

function Build-ActionManifest {
    $controllers = @(
        [ordered]@{ controller_type = 'oculus_touch';           binding_url = 'bindings_oculus_touch.json' },
        [ordered]@{ controller_type = 'knuckles';               binding_url = 'bindings_knuckles.json' },
        [ordered]@{ controller_type = 'vive_cosmos_controller'; binding_url = 'bindings_vive_cosmos_controller.json' },
        [ordered]@{ controller_type = 'vive_controller';        binding_url = 'bindings_vive_controller.json' },
        [ordered]@{ controller_type = 'holographic_controller'; binding_url = 'bindings_holographic_controller.json' },
        [ordered]@{ controller_type = 'hpmotioncontroller';     binding_url = 'bindings_hpmotioncontroller.json' }
    )

    $actions = @(
        # /actions/base (always active)
        [ordered]@{ name = '/actions/base/in/pose_lefthand';      type = 'pose' },
        [ordered]@{ name = '/actions/base/in/pose_righthand';     type = 'pose' },
        [ordered]@{ name = '/actions/base/out/vibration_left';    type = 'vibration' },
        [ordered]@{ name = '/actions/base/out/vibration_right';   type = 'vibration' },
        [ordered]@{ name = '/actions/base/in/skeleton_lefthand';  type = 'skeleton'; skeleton = '/skeleton/hand/left' },
        [ordered]@{ name = '/actions/base/in/skeleton_righthand'; type = 'skeleton'; skeleton = '/skeleton/hand/right' },

        # /actions/main (active during gameplay; usage = single per CR-52 Decision #3)
        [ordered]@{ name = '/actions/main/in/Walk';               type = 'vector2' },
        [ordered]@{ name = '/actions/main/in/Turn';               type = 'vector2' },
        [ordered]@{ name = '/actions/main/in/LeftTrigger';        type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/RightTrigger';       type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/LeftGrip';           type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/RightGrip';          type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/EquipCamera';        type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/EquipFlashlight';    type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/FlipFlashlightGrip'; type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/CameraZoom';         type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/Pause';              type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/LeftStickClick';     type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/RightStickClick';    type = 'boolean' },
        [ordered]@{ name = '/actions/main/in/LeftTrackpad';       type = 'vector2';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/RightTrackpad';      type = 'vector2';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/ReloadFlashlight';   type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/main/in/ReloadCamera';       type = 'boolean';  requirement = 'optional' },

        # /actions/menu (layered at higher priority over /actions/main when UI / pause / phone menu is active)
        [ordered]@{ name = '/actions/menu/in/MenuSelect';         type = 'boolean' },
        [ordered]@{ name = '/actions/menu/in/MenuConfirm';        type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/menu/in/MenuBack';           type = 'boolean' },
        [ordered]@{ name = '/actions/menu/in/MenuPause';          type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/menu/in/MenuNavigate';       type = 'vector2' },
        [ordered]@{ name = '/actions/menu/in/MenuNavigateAlt';    type = 'vector2';  requirement = 'optional' },
        [ordered]@{ name = '/actions/menu/in/MenuUp';             type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/menu/in/MenuDown';           type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/menu/in/MenuLeft';           type = 'boolean';  requirement = 'optional' },
        [ordered]@{ name = '/actions/menu/in/MenuRight';          type = 'boolean';  requirement = 'optional' }
    )

    $actionSets = @(
        [ordered]@{ name = '/actions/main'; usage = 'single' },
        [ordered]@{ name = '/actions/menu'; usage = 'single' },
        [ordered]@{ name = '/actions/base'; usage = 'hidden' }
    )

    $localization = @(
        [ordered]@{
            language_tag                         = 'en_us'
            '/actions/base'                      = 'Tracking & Haptics'
            '/actions/base/in/pose_lefthand'     = 'Left Hand Pose'
            '/actions/base/in/pose_righthand'    = 'Right Hand Pose'
            '/actions/base/out/vibration_left'   = 'Left Hand Haptics'
            '/actions/base/out/vibration_right'  = 'Right Hand Haptics'
            '/actions/base/in/skeleton_lefthand' = 'Left Hand Skeleton'
            '/actions/base/in/skeleton_righthand'= 'Right Hand Skeleton'
            '/actions/main'                      = 'Gameplay'
            '/actions/main/in/Walk'              = 'Move'
            '/actions/main/in/Turn'              = 'Turn / Jump Up / Crouch Down'
            '/actions/main/in/LeftTrigger'       = 'Left Tool Trigger (Flashlight Beam)'
            '/actions/main/in/RightTrigger'      = 'Right Tool Trigger (Camera Shutter)'
            '/actions/main/in/LeftGrip'          = 'Left Hand Grip (Grab / Interact / Ladder)'
            '/actions/main/in/RightGrip'         = 'Right Hand Grip (Grab / Interact / Ladder)'
            '/actions/main/in/EquipCamera'       = 'Equip / Holster / Flip Grip (Hold = Reload Battery when enabled)'
            '/actions/main/in/EquipFlashlight'   = 'Equip / Holster / Flip Grip (Hold = Reload Battery when enabled)'
            '/actions/main/in/FlipFlashlightGrip'= 'Flip Flashlight Grip (Overhand / Underhand)'
            '/actions/main/in/CameraZoom'        = 'Camera Zoom Step'
            '/actions/main/in/Pause'             = 'Open Pause & Phone Menu'
            '/actions/main/in/LeftStickClick'    = 'Recenter (Tap with R3) / Belt Height (Hold with R3) / Sprint (Hand Cal: Opposite Grip + A/X 1.0s)'
            '/actions/main/in/RightStickClick'   = 'Camera Flash (Tap) / Recenter (Tap with L3) / Belt Height (Hold with L3) (Hand Cal: Opposite Grip + A/X 1.0s)'
            '/actions/main/in/LeftTrackpad'      = 'Left Touchpad (Swipe Up = Overhand Grip / Swipe Down = Battery in Classic Mode)'
            '/actions/main/in/RightTrackpad'     = 'Right Touchpad (Camera Zoom / Bottom Click = Battery in Classic Mode)'
            '/actions/main/in/ReloadFlashlight'  = 'Quick Reload Flashlight Battery'
            '/actions/main/in/ReloadCamera'      = 'Quick Reload Camera Battery'
            '/actions/menu'                      = 'Menu & Phone UI'
            '/actions/menu/in/MenuSelect'        = 'Cursor Click (Trigger)'
            '/actions/menu/in/MenuConfirm'       = 'Confirm Highlighted Item (Enter / A / Trackpad Click)'
            '/actions/menu/in/MenuBack'          = 'Back / Close Menu'
            '/actions/menu/in/MenuPause'         = 'Toggle Pause Menu'
            '/actions/menu/in/MenuNavigate'      = 'Cursor & Navigation (Primary Stick / Pad)'
            '/actions/menu/in/MenuNavigateAlt'   = 'Cursor & Navigation (Secondary Stick / Pad)'
            '/actions/menu/in/MenuUp'            = 'Navigate Up'
            '/actions/menu/in/MenuDown'          = 'Navigate Down'
            '/actions/menu/in/MenuLeft'          = 'Navigate Left'
            '/actions/menu/in/MenuRight'         = 'Navigate Right'
        }
    )

    return [ordered]@{
        default_bindings = $controllers
        actions          = $actions
        action_sets      = $actionSets
        localization     = $localization
    }
}

$deadzoneParam = [ordered]@{ deadzone_pct = '10' }
$knucklesGripParam = [ordered]@{
    force_input                = 'force'
    click_activate_threshold   = '0.50'
    click_deactivate_threshold = '0.25'
}

function Build-StandardStickLayout {
    param(
        [string]$ControllerType,
        [string]$Name,
        [string]$Description,
        [string]$StickName,
        [bool]$IsKnuckles = $false,
        [bool]$IsWmr = $false
    )
    $gripParams = if ($IsKnuckles) { $knucklesGripParam } else { $null }

    $mainSources = @(
        (New-Vector2Source "/user/hand/left/input/$StickName"  'joystick' '/actions/main/in/Walk' '/actions/main/in/LeftStickClick'  $deadzoneParam),
        (New-Vector2Source "/user/hand/right/input/$StickName" 'joystick' '/actions/main/in/Turn' '/actions/main/in/RightStickClick' $deadzoneParam),
        (New-ButtonSource '/user/hand/left/input/trigger'  '/actions/main/in/LeftTrigger'),
        (New-ButtonSource '/user/hand/left/input/grip'     '/actions/main/in/LeftGrip' $gripParams),
        (New-ButtonSource '/user/hand/right/input/trigger' '/actions/main/in/RightTrigger'),
        (New-ButtonSource '/user/hand/right/input/grip'    '/actions/main/in/RightGrip' $gripParams)
    )

    if ($IsWmr) {
        $mainSources += @(
            (New-Vector2Source '/user/hand/right/input/trackpad' 'trackpad' '/actions/main/in/RightTrackpad' '/actions/main/in/ReloadCamera'),
            (New-ButtonSource '/user/hand/right/input/application_menu' '/actions/main/in/EquipCamera'),
            (New-Vector2Source '/user/hand/left/input/trackpad'  'trackpad' '/actions/main/in/LeftTrackpad' '/actions/main/in/EquipFlashlight'),
            (New-ButtonSource '/user/hand/left/input/application_menu'  '/actions/main/in/Pause')
        )
    }
    else {
        $leftFace1 = if ($IsKnuckles) { 'a' } else { 'x' }
        $leftFace2 = if ($IsKnuckles) { 'b' } else { 'y' }
        $mainSources += @(
            (New-ButtonSource '/user/hand/right/input/a' '/actions/main/in/EquipCamera'),
            (New-ButtonSource '/user/hand/right/input/b' '/actions/main/in/Pause'),
            (New-ButtonSource "/user/hand/left/input/$leftFace1" '/actions/main/in/CameraZoom'),
            (New-ButtonSource "/user/hand/left/input/$leftFace2" '/actions/main/in/EquipFlashlight')
        )
        if ($IsKnuckles) {
            $mainSources += @(
                (New-Vector2Source '/user/hand/left/input/trackpad'  'trackpad' '/actions/main/in/LeftTrackpad'  '/actions/main/in/ReloadFlashlight'),
                (New-Vector2Source '/user/hand/right/input/trackpad' 'trackpad' '/actions/main/in/RightTrackpad' '/actions/main/in/ReloadCamera')
            )
        }
    }

    $menuSources = @(
        (New-Vector2Source "/user/hand/left/input/$StickName"  'joystick' '/actions/menu/in/MenuNavigate'    $null $deadzoneParam),
        (New-Vector2Source "/user/hand/right/input/$StickName" 'joystick' '/actions/menu/in/MenuNavigateAlt' $null $deadzoneParam),
        (New-ButtonSource '/user/hand/left/input/trigger'  '/actions/menu/in/MenuSelect'),
        (New-ButtonSource '/user/hand/right/input/trigger' '/actions/menu/in/MenuSelect')
    )
    if ($IsWmr) {
        $menuSources += @(
            (New-ButtonSource '/user/hand/right/input/trackpad'         '/actions/menu/in/MenuConfirm'),
            (New-ButtonSource '/user/hand/right/input/application_menu' '/actions/menu/in/MenuBack'),
            (New-ButtonSource '/user/hand/left/input/application_menu'  '/actions/menu/in/MenuPause')
        )
    }
    else {
        $menuSources += @(
            (New-ButtonSource '/user/hand/right/input/a' '/actions/menu/in/MenuConfirm'),
            (New-ButtonSource '/user/hand/right/input/b' '/actions/menu/in/MenuBack')
        )
    }

    return (New-BindingDocument -ControllerType $ControllerType -Name $Name -Description $Description -MainSources $mainSources -MenuSources $menuSources)
}

function Build-ViveWandsLayout {
    $mainSources = @(
        (New-Vector2Source '/user/hand/left/input/trackpad'  'trackpad' '/actions/main/in/Walk' '/actions/main/in/LeftStickClick'  $deadzoneParam),
        (New-Vector2Source '/user/hand/right/input/trackpad' 'trackpad' '/actions/main/in/Turn' '/actions/main/in/RightStickClick' $deadzoneParam),
        (New-ButtonSource '/user/hand/left/input/trigger'  '/actions/main/in/LeftTrigger'),
        (New-ButtonSource '/user/hand/left/input/grip'     '/actions/main/in/LeftGrip'),
        (New-ButtonSource '/user/hand/right/input/trigger' '/actions/main/in/RightTrigger'),
        (New-ButtonSource '/user/hand/right/input/grip'    '/actions/main/in/RightGrip'),
        (New-ButtonSource '/user/hand/right/input/application_menu' '/actions/main/in/EquipCamera'),
        (New-ButtonSource '/user/hand/left/input/application_menu'  '/actions/main/in/Pause')
    )

    $menuSources = @(
        (New-Vector2Source '/user/hand/left/input/trackpad'  'trackpad' '/actions/menu/in/MenuNavigate'    $null                         $deadzoneParam),
        (New-Vector2Source '/user/hand/right/input/trackpad' 'trackpad' '/actions/menu/in/MenuNavigateAlt' '/actions/menu/in/MenuConfirm' $deadzoneParam),
        (New-ButtonSource '/user/hand/left/input/trigger'           '/actions/menu/in/MenuSelect'),
        (New-ButtonSource '/user/hand/right/input/trigger'          '/actions/menu/in/MenuSelect'),
        (New-ButtonSource '/user/hand/right/input/application_menu' '/actions/menu/in/MenuBack'),
        (New-ButtonSource '/user/hand/left/input/application_menu'  '/actions/menu/in/MenuPause')
    )

    return (New-BindingDocument -ControllerType 'vive_controller' -Name 'INFRA VR - HTC Vive Wands' -Description 'HTC Vive Wands layout for INFRA VR' -MainSources $mainSources -MenuSources $menuSources)
}

$filesToGenerate = [ordered]@{
    'action_manifest.json'                 = (Build-ActionManifest)
    'bindings_oculus_touch.json'           = (Build-StandardStickLayout 'oculus_touch' 'INFRA VR - Default Layout (Oculus Touch)' 'Default VR layout for INFRA VR (Oculus Touch / Quest)' 'joystick' $false $false)
    'bindings_knuckles.json'               = (Build-StandardStickLayout 'knuckles' 'INFRA VR - Default Layout (Index Controllers)' 'Default VR layout for INFRA VR (Index Controllers)' 'thumbstick' $true $false)
    'bindings_vive_cosmos_controller.json' = (Build-StandardStickLayout 'vive_cosmos_controller' 'INFRA VR - Default Layout (Vive Cosmos)' 'Default VR layout for INFRA VR (Vive Cosmos)' 'joystick' $false $false)
    'bindings_hpmotioncontroller.json'     = (Build-StandardStickLayout 'hpmotioncontroller' 'INFRA VR - Default Layout (HP Reverb G2)' 'Default VR layout for INFRA VR (HP Reverb G2 Motion Controller)' 'joystick' $false $false)
    'bindings_holographic_controller.json' = (Build-StandardStickLayout 'holographic_controller' 'INFRA VR - Default Layout (WMR)' 'Default VR layout for INFRA VR (Windows Mixed Reality)' 'joystick' $false $true)
    'bindings_vive_controller.json'        = (Build-ViveWandsLayout)
}

function Test-JsonEqual([object]$Expected, [object]$Actual) {
    return [string]::Equals(
        ($Expected | ConvertTo-Json -Depth 16 -Compress),
        ($Actual   | ConvertTo-Json -Depth 16 -Compress),
        [System.StringComparison]::Ordinal)
}

if (-not $CheckOnly) {
    foreach ($entry in $filesToGenerate.GetEnumerator()) {
        $outPath = Join-Path $manifestDir $entry.Key
        Write-JsonNoBom -Path $outPath -Data $entry.Value
    }
    Write-Host "[OK] Generated $($filesToGenerate.Count) SteamVR manifest/binding files in $manifestDir"
}

$manifestJson = [System.IO.File]::ReadAllText((Join-Path $manifestDir 'action_manifest.json'), [System.Text.Encoding]::UTF8) | ConvertFrom-Json
$validActions = @{}
foreach ($act in $manifestJson.actions) {
    $validActions[$act.name] = $act.type
}

$requiredBaseHaptics = @{
    '/actions/base/out/vibration_left'  = '/user/hand/left/output/haptic'
    '/actions/base/out/vibration_right' = '/user/hand/right/output/haptic'
}
$requiredBasePoses = @{
    '/actions/base/in/pose_lefthand'  = '/user/hand/left/pose/raw'
    '/actions/base/in/pose_righthand' = '/user/hand/right/pose/raw'
}
$requiredBaseSkeleton = @{
    '/actions/base/in/skeleton_lefthand'  = '/user/hand/left/input/skeleton/left'
    '/actions/base/in/skeleton_righthand' = '/user/hand/right/input/skeleton/right'
}

# Validate all JSON files on disk (0 unexpected extra JSONs, 0 BOMs, 0 duplicate sources, valid action cross-refs, /actions/base required entries, exact structural parity).
foreach ($diskJson in (Get-ChildItem -LiteralPath $manifestDir -Filter '*.json' -File)) {
    if (-not $filesToGenerate.Contains($diskJson.Name)) {
        throw "Unexpected extra JSON file in SteamVRActionManifest directory: $($diskJson.Name)"
    }
}
foreach ($entry in $filesToGenerate.GetEnumerator()) {
    $name = $entry.Key
    $filePath = Join-Path $manifestDir $name
    if (-not (Test-Path -LiteralPath $filePath)) {
        throw "Missing SteamVR manifest file: $filePath"
    }
    $bytes = [System.IO.File]::ReadAllBytes($filePath)
    if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) {
        throw "BOM detected in ${filePath}: OpenVR expects UTF-8 without BOM."
    }
    $parsed = [System.IO.File]::ReadAllText($filePath, [System.Text.Encoding]::UTF8) | ConvertFrom-Json
    if ($CheckOnly) {
        if (-not (Test-JsonEqual $entry.Value $parsed)) {
            throw "Out-of-date SteamVR JSON file '$name': re-run tools\gen_bindings.ps1"
        }
    }
    if ($name -like 'bindings_*.json') {
        $baseSet = $parsed.bindings.'/actions/base'
        if (-not $baseSet) {
            throw "Missing '/actions/base' binding set in $name"
        }
        foreach ($pair in @(
            @{ Section = 'haptics';  Items = $baseSet.haptics;  Required = $requiredBaseHaptics;  ExpectedType = 'vibration' },
            @{ Section = 'poses';    Items = $baseSet.poses;    Required = $requiredBasePoses;    ExpectedType = 'pose' },
            @{ Section = 'skeleton'; Items = $baseSet.skeleton; Required = $requiredBaseSkeleton; ExpectedType = 'skeleton' }
        )) {
            $seenBase = @{}
            foreach ($item in @($pair.Items)) {
                $outAct = $item.output
                if (-not $validActions.ContainsKey($outAct) -or $validActions[$outAct] -ne $pair.ExpectedType) {
                    throw "Invalid /actions/base/$($pair.Section) output '$outAct' in $name"
                }
                $seenBase[$outAct] = $item.path
            }
            foreach ($reqKey in $pair.Required.Keys) {
                if (-not $seenBase.ContainsKey($reqKey) -or $seenBase[$reqKey] -ne $pair.Required[$reqKey]) {
                    throw "Missing or mismatched required /actions/base $($pair.Section) entry '$reqKey' -> '$($pair.Required[$reqKey])' in $name"
                }
            }
        }
        foreach ($setProp in $parsed.bindings.PSObject.Properties) {
            $seen = @{}
            foreach ($src in $setProp.Value.sources) {
                $p = "$($src.mode)::$($src.path)"
                if ($seen.ContainsKey($p)) {
                    throw "Duplicate binding source '$p' in $name ($($setProp.Name))"
                }
                $seen[$p] = $true
                if ($src.inputs) {
                    foreach ($inProp in $src.inputs.PSObject.Properties) {
                        if ($src.mode -eq 'button' -and $inProp.Name -eq 'double') {
                            throw "Forbidden 'double' button activator in $name ($($setProp.Name) -> $($src.path)): conflicts with immediate 'click' in SteamVR"
                        }
                        $outAct = $inProp.Value.output
                        if (-not $validActions.ContainsKey($outAct)) {
                            throw "Unknown action output '$outAct' in $name ($($setProp.Name))"
                        }
                    }
                }
            }
        }
    }
}

Write-Host "[OK] Validated all $($filesToGenerate.Count) SteamVR JSON files cleanly (0 BOMs, 0 duplicate sources, all actions verified)."
