<p align="center">
  <img src="docs/banner.png" alt="INFRA VR — Native 6DOF OpenVR & Vulkan Mod for INFRA" width="100%">
</p>

# INFRA VR — Native 6DOF OpenVR & Vulkan Mod for INFRA

<p>
  <img src="https://img.shields.io/badge/Status-v0.2.0-orange.svg" height="20" alt="Status: v0.2.0">
  <img src="https://img.shields.io/badge/License-MIT%20(Mod%20Code)-blue.svg" height="20" alt="License: MIT (Mod Code)">
  <img src="https://img.shields.io/badge/Platform-Windows%20x86%20%7C%20SteamVR-0078D6.svg" height="20" alt="Platform: Windows x86">
  <a href="https://www.youtube.com/watch?v=UdWe6QkaFRY"><img src="https://img.shields.io/badge/YouTube-Demo%20Video-FF0000?logo=youtube&logoColor=white" height="20" alt="Demo Video on YouTube"></a>
</p>

**INFRA VR** adds full 6DOF SteamVR support to **[INFRA](https://store.steampowered.com/app/251110/INFRA/)** using **DXVK** (Vulkan), without patching `infra.exe` or game `.vpk` archives (any modified overrides are backed up automatically and restored by `uninstall_vr.bat`).

> [!CAUTION]
> **Photosensitivity Warning:** Taking a photo with the camera close to your face triggers a bright flash effect. You can lower or turn it off completely in `VR/config.txt` by setting `CameraFlashBlindingStrength` (`0.0` = off, `1.0` = default, up to `2.0`).

> [!WARNING]
> **Controllers:** Tested on **Valve Index** and **Meta Quest 3** (pre-calibrated profiles are included for both). Other controllers (Reverb G2, Vive Wands, Cosmos, WMR, Pico) work as well, but need a quick one-time hand calibration in-game (PRs for `dist/VR/controller_profiles.txt` are welcome — see [Calibration](#calibration)).

---

## Demo Video (`v0.1.0`)

<p align="center">
  <a href="https://www.youtube.com/watch?v=UdWe6QkaFRY">
    <img src="docs/demo_video_thumb.jpg" alt="INFRA VR v0.1.0 — Demo Video on YouTube" width="640">
  </a>
</p>

---

## What's New in `v0.2.0`

* **Major CPU Performance Boost & Smooth Frame Pacing ([#1](https://github.com/1mannlan/Infra-VR/issues/1)):** Significantly improved performance in CPU-heavy scenes like the **Water Treatment** plant (nearly doubling FPS under CPU bottlenecks via reused stereo shadow maps, optimized water reflections, and lower main-thread CPU overhead) and fixed head-tracking / framedrop jitter under heavy CPU load.
* **Standard DXVK `v3.1.1` & 2D Fallback:** Switches from a custom DXVK build to standard **DXVK `v3.1.1`** (with a **`v2.7.1`** option for older GPUs) and falls back to normal 2D mode if SteamVR isn't running.
* **Simpler Inventory Setting (`InventoryMode`):** Pick **`holster`** (default waist belt, no button conflicts) or **`classic`** (button equip & quick reload) in `VR/config.txt`.
* **New Calibration & Hand Mirror Panel:** Quick belt height (**`L3 + R3`**), opposite-hand alignment (**`Grip + A/X`**) saved per controller type and per tool, translucent 3D controller guides, and a floating **Hand Alignment Panel** to mirror or reset the active controller (`Mirror L → R`, `Symmetrize 50/50`, `Mirror R → L`, `Undo`, `Reset`).
* **VR Subtitles & Physical Crouching (ON by default):** Readable head-tracked VR subtitles whenever closed captions are enabled in INFRA's Audio menu (`SubtitlesMinDuration=3.0`), plus physical room-scale crouching (`RealCrouch=true`; set `false` in `VR/config.txt` if playing seated).
* **New Optional Settings (OFF by default):** **Hand-Directed Movement** (`MoveRelativeTo=hand`), **Touch-to-Open Doors** (`TouchToOpenDoors=true`, default now uses **Grip**), optional **Bloom/Tonemapping** (`VRPostProcessing=true`), **Skip VR Intro** (`SkipIntro=true` / `-skipvrintro`), and pillarboxed desktop mirror (`MirrorFill=false`).
* **Fixed Left-Handed Mode (`LeftHanded=true`):** Fully fixed since `v0.1.0` — camera LCD and 3D smartphone screens stay rigidly locked on the mirrored devices, the flashlight beam aligns 1:1 with the lens, and triggers, trackpads, phone touch, and face buttons (Pause/Phone, Menu Confirm/Back, Zoom, Flashlight Flip/Equip) mirror cleanly while keeping standard movement/turn sticks (**Left Stick** = Move + **`L3`** Sprint, **Right Stick** = Turn/Jump/Crouch + **`R3`** Flash Mode).
* **Gameplay, Water & Visual Polish:** Fixed incorrect VR hand lighting that caused hands to shimmer and look glossy/metallic in dark areas (such as the raft tunnel), properly scaled loose batteries in hand (3× D-cells / 2× AA-cells), pre-calibrated **Meta Quest 3** profile alongside Valve Index, **8× MSAA** by default, sharper stereo water reflections (`WaterReflections` / `WaterResolution`), and major fixes for keypads, in-game computers, and raft/vehicles ([#1](https://github.com/1mannlan/Infra-VR/issues/1)).
* **Upgrading from `v0.1.0`:** Reset or re-select the default **INFRA VR** bindings in SteamVR after updating. If you used button controls before, set `InventoryMode=classic` in `VR/config.txt` (old `BatteryInventoryMode` / `BeltHolsterEnabled` / `AllowQuickReload` keys were removed; existing top-level hand offsets migrate automatically into `[controller:<type>]` sections).

> See [`CHANGELOG.md`](CHANGELOG.md) for the full list of changes.

---

## Key Features

* **Full 6DOF Vulkan VR:** Smooth VR rendering with up to **8× MSAA**, lower RAM usage via DXVK, and automatic 2D fallback when SteamVR is closed.
* **Waist Belt & Battery Reloading:** Reach to your hips to grab or holster the **Flashlight** and **DSLR Camera**, pull **D** / **AA** batteries from your belt, and touch them to your gear to reload (or use `InventoryMode=classic` for button controls).
* **Flashlight & DSLR Camera:** Independent **Flashlight / SuperFlashlight** (overhand/underhand grip flip, High-Beam Boost, battery LED ring) and **DSLR Camera** (live LCD screen, `1.0×`–`3.0×` zoom, and Auto/On/Off flash).
* **5-Finger Hands & Physics Grabbing:** Animated VR hands with surface collision, haptics, 1:1 grabbing, hand-to-hand transfers, prop pushing (plus optional `TouchToOpenDoors=true`), and touch controls on the 3D Smartphone Pause Menu.
* **3D Menus & Terminals:** Native VR support for the Main Menu Laptop, Options Binder, Chapter Projector, 3D Smartphone, in-game computers, and keypads.
* **3D Spatial Audio:** Built-in **Steam Audio** 3D sound with height, wall occlusion, and room reverb (plus a `native` stereo option).

---

## Installation

1. Make sure **INFRA**, **SteamVR**, and the **[Microsoft Visual C++ 2015–2022 Redistributable (x86)](https://aka.ms/vs/17/release/vc_redist.x86.exe)** are installed.
2. Download and extract **`Infra-VR-v0.2.0.zip`** from **[Releases](https://github.com/1mannlan/Infra-VR/releases)** into any folder you like.
   * The extracted folder does **not** need to be inside your INFRA game folder, though placing it as a subfolder inside `<INFRA>` (e.g. `<INFRA>/Infra-VR/`) works fine too *(just don't unpack the ZIP flat on top of `infra.exe` if you want to use `install_vr.bat`)*.
3. Run **`install_vr.bat`** (or **`start_infra_vr.bat`** to install and launch INFRA in VR right away).
   * Automatically detects your INFRA folder and backs up any existing `bin/d3d9.dll` to `bin/d3d9.dll.bak`.
   * **Older GPUs (no Vulkan 1.4):** Copy `optional/dxvk-2.7.1/dxvk_d3d9.dll` over `<INFRA>/bin/dxvk_d3d9.dll` (and `<INFRA>/infra/bin/dxvk_d3d9.dll` if present). Future runs of `install_vr.bat` / `start_infra_vr.bat` automatically preserve DXVK `v2.7.1`.
4. Run **`uninstall_vr.bat`** anytime to restore standard 2D mode (keeps your `VR/config.txt`).

<details>
<summary><strong>Manual Installation & Launch Options</strong></summary>

Copy the contents of the extracted ZIP (or `dist/` in a source checkout) into your `<INFRA>` folder:
* `bin/d3d9.dll`, `bin/dxvk_d3d9.dll`, `bin/openvr_api.dll`, `bin/phonon.dll` → `<INFRA>/bin/` *(and `d3d9.dll` + `dxvk_d3d9.dll` into `<INFRA>/infra/bin/` if present)*
* `VR/*` → `<INFRA>/VR/`
* `infra/materials/*`, `infra/models/vr/*`, `infra/resource/*`, `infra/vgui/fonts/INFRAicons.vfont` → `<INFRA>/infra/`
* Copy `infra/materials/models/characters/player_hands.vmt` to `<INFRA>/infra/custom/infra_vr/materials/models/characters/player_hands.vmt`
* Copy `infra/vgui/fonts/INFRAicons.vfont` to `<INFRA>/platform/vgui/fonts/INFRAicons.vfont`

Start **SteamVR** and launch INFRA normally through Steam *(no launch options required — the mod applies all VR render/threading settings automatically)*, or optionally set these Steam launch options for clean stereo audio & fast startup:
```text
-windowed -nojoy -novid +windows_speaker_config 0 +snd_surround_speakers 0 +snd_legacy_surround 0
```
*(When launching `infra.exe` directly outside Steam, prepend `-steam -game infra -w 1280 -h 720`.)*
</details>

---

## VR Controls

Default bindings are included for **Meta Quest / Touch**, **Valve Index**, **HTC Vive Wands**, **Vive Cosmos**, **WMR**, and **HP Reverb G2** (customizable anytime in SteamVR Controller Bindings):

| Action | Left Controller | Right Controller |
| :--- | :--- | :--- |
| **Move / Sprint** | Left Stick / Left Stick Click (`L3`) | — |
| **Turn / Jump / Crouch** | — | Right Stick Left/Right • Up = Jump • Down = Crouch |
| **Grab / Interact (`+use`)** | **Left Grip** *(Index: also finger curl)* | **Right Grip** *(Index: also finger curl)* |
| **Waist Belt Holster & Batteries** *(default `holster` mode)* | Left Hip + **Left Grip** *(Flashlight / D-Cell)* | Right Hip + **Right Grip** *(Camera / AA-Cell)* |
| **Take Photo / Flashlight / UI Click** | **Left Trigger** *(Flashlight On/Off; hold `1s` = SuperFlashlight Boost)* | **Right Trigger** *(Photo / UI Click / bare-hand Keypad Click)* |
| **Flash Mode (`Auto`/`On`/`Off`)** | — | **Right Stick Click (`R3`, short tap)** |
| **Camera Zoom (`1.0×`–`3.0×`)** | **X** *(Quest/G2/Cosmos)* or **Left A** *(Index)* step zoom | **Right Trackpad Up/Down** *(Index/WMR)*; **Right App-Menu** *(Vive)* |
| **Flip Flashlight Grip** | **Left Trackpad Swipe Up**; **Y** / **Left B** *(holster mode)*; or auto-matched from belt | — |
| **Pause Menu / Back / Confirm** | **Left App-Menu** *(WMR/Vive)* | **B** *(Pause/Back)* • **A** / **Right Trackpad Click** *(Confirm)* |
| **Recenter / Belt Height** | Tap **`L3 + R3`** *(recenter)* • Hold **`L3 + R3` (`0.8s`)** *(belt height)* | Same |
| **Calibrate Hand / Tool** | Hold **Left Grip + Left A/X (`1.0s`)** → calibrates **Right Hand** | Hold **Right Grip + Right A (`1.0s`)** → calibrates **Left Hand** |
| **Hand Alignment & Mirror Panel** | Tap **B/Y** *(Vive/WMR: **Stick/Trackpad Click**)* while calibrating • Hold **Both Grips (`1.0s`)** in pause menu • **`F9`** | Same |

> **Classic Mode (`InventoryMode=classic`):** Hides the waist belt and maps **A** / **Y** (or **Left B** / **App-Menu**) short tap to equip/holster and `0.45s` hold (or trackpad swipe-down / Index & WMR trackpad click) to quick-reload.
> **In-Game Computers:** Point your extended virtual index finger (or move the stick) and pull **Trigger** (or press **A**) to click; press **B** to exit.
> **Left-Handed Mode (`LeftHanded=true`):** Mirrors hands, tools, camera/phone displays, triggers, trackpads, and face buttons (**Left B/Y** = Pause/Phone & Back, **Left A/X** = Menu Confirm / Classic Camera, **Right B** = Flashlight Flip/Equip, **Right A** = Camera Zoom). Movement and turn sticks stay standard (**Left Stick** = Move + **`L3`** Sprint, **Right Stick** = Turn/Jump/Crouch + **`R3`** Flash Mode).

---

## Calibration

Belt height and hand/tool offsets are completely separate and save automatically to `VR/config.txt` — belt height is stored globally for your body, while hand/tool offsets are saved per controller type under `[controller:<type>]` sections (so switching headsets/controllers keeps each calibration separate). While calibrating, translucent 3D models of your real SteamVR controllers appear automatically so you can align your virtual hands directly to them.

### 1. Waist Belt Height
Hold both controllers at your comfortable hip height and **hold `L3 + R3` for `0.8s`**. The belt snaps to that height without touching your hand offsets.

### 2. Hand & Tool Alignment (Rough → Fine)
1. **Rough alignment (using the visible 3D controller models):**
   * On one controller, **hold `Grip + A`** *(or **`Grip + X`** on left Quest/G2/Cosmos; **App-Menu** on Vive/WMR)* for **`1.0s`**. The **opposite** controller vibrates, freezes its virtual hand, and displays translucent 3D controller models.
   * Move and rotate your real opposite controller until the frozen virtual hand sits naturally on the visible 3D controller grip. *(Release **A** while keeping **Grip** held to test live, press **A** again to re-freeze.)*
   * Release **Grip** to save (double vibration), then repeat once from the other controller (or mirror directly via the **Hand Alignment Panel** below).
2. **Fine alignment (fingertip touch-to-align):**
   * Once both hands roughly match your controllers, touch the tips of both **virtual index fingers** together in-game.
   * Hold **`Grip + A/X`** (`1.0s`) on one controller, move the opposite real hand until your **real index fingertips touch** at the exact same spot as the frozen virtual ones, and release **Grip** to save.
   * Optionally click **`Symmetrize 50/50`** on the **Hand Alignment Panel** to remove any remaining tiny left/right difference.

> **Fine-tuning Tools:** Equip the **Camera**, **Flashlight** (separately for **underhand** and **overhand** grip), or **3D Smartphone**, then run the same opposite-hand **`Grip + A`** calibration. All phone/menu clicks are automatically locked out while calibrating.

### 3. Hand Alignment & Mirror Panel
Open the floating **Hand Alignment Panel** anytime without freezing either hand by opening the Pause Menu (`B`) and **holding `Left Grip + Right Grip` for `1.0s`**, tapping **`B`** *(or **Stick/Trackpad Click** on Vive/WMR)* while calibrating bare hands, or pressing **`F9`** on your keyboard.
* Shows your active controller type, live Left-vs-Right position/angle offset gauges, and translucent 3D models of your real SteamVR controllers (toggleable via **`Controllers: ON/OFF`**).
* Point your index finger (green laser) + Trigger to click **`Mirror L → R`**, **`Symmetrize 50/50`**, **`Mirror R → L`**, **`Undo`**, **`Reset`**, or **`Save & Close`**.

> **Share Your Controller Profile (Pull Request):** Your calibrated offsets are saved in `<INFRA>/VR/config.txt` under a `[controller:<type>]` section (e.g. `[controller:vive_controller]`, `[controller:hpmotioncontroller]`). To contribute a default profile for other players:
> 1. Calibrate both hands (and optionally tools) in-game until they feel 1:1.
> 2. Open `<INFRA>/VR/config.txt` and copy your `[controller:<type>]` block (rename the header from `[controller:<type>]` to `[<type>]`).
> 3. Open [`dist/VR/controller_profiles.txt`](dist/VR/controller_profiles.txt) on GitHub, click the **pencil (Edit)** icon to fork and paste your block above `[default]`, and submit a **Pull Request** *(or simply paste the block into a [GitHub Issue](https://github.com/1mannlan/Infra-VR/issues))*.

---

## Configuration (`VR/config.txt`)

Most settings hot-reload live in-game whenever you save `VR/config.txt`. Popular options:

* `InventoryMode=holster` — `holster` (waist belt) or `classic` (controller buttons + quick reload).
* `RealCrouch=true` — Duck physically in room-scale to crouch in-game *(if playing seated, set `RealCrouch=false`, or tap **`L3 + R3`** to recenter after standing up)*.
* `MoveRelativeTo=head` — Set to `hand` to walk in your controller's direction instead of where you look.
* `LeftHanded=false` — Left-handed mode (mirrors hands, tools, displays, triggers, trackpads, and face buttons while keeping standard Left-Stick Move + `L3` Sprint / Right-Stick Turn + `R3` Flash Mode).
* `AntiAliasing=8` — `0`, `2`, `4`, or `8` MSAA (default `8`; lower to `4` or `2` on weaker GPUs; requires restart).
* `RenderWindow=0` / `MirrorFill=false` — Set `RenderWindow=1` for desktop mirror (`MirrorFill=false` = black bars, `true` = center crop).
* `VRPostProcessing=false` — Optional Source bloom & tonemapping in VR.
* `SkipIntro=false` — Skip the 3D VR startup splash intro on launch (requires restart; also available as launch option `-skipvrintro`).
* `CameraFlashBlindingStrength=1.0` — Camera flash glare multiplier (`0.0` = off, `1.0` = default, up to `2.0`).

<details>
<summary><strong>Additional <code>VR/config.txt</code> Options</strong></summary>

| Setting | Default | Notes |
| :--- | :--- | :--- |
| `TurnSpeed` / `SnapTurning` / `SnapTurnAngle` | `0.15` / `false` / `45.0` | Smooth or snap turning (`5`–`180°`). |
| `VRScale` / `IPDScale` | `43.2` / `1.0` | World scale (Source units/m) and IPD multiplier. |
| `RenderScale` / `MaxEyeResolution` | `1.0` / `4096` | Eye resolution multiplier (`0.5`–`2.0`) and max per-eye pixel cap (restart). |
| `DesktopWindowWidth` / `DesktopWindowHeight` | `1280` / `720` | Desktop window/mirror size (restart). |
| `UseTipDistance` / `UseTouchRadius` | `9.0` / `15.0` | Fingertip switch reach & close-range touch radius (cm). |
| `TouchToOpenDoors` | `false` | Open/close doors by touching them with an open hand (`false` = use Grip). |
| `MenuSeatHeight` / `MenuSeatForward` | `23.5` / `0.0` | Main menu laptop seat offsets (cm). |
| `IntroSeatHeight` / `CarSeatHeight` | `5.0` / `15.0` | Chapter 1 chair & Chapter 2 car seat height offsets (cm). |
| `RealCrouchDropCm` / `RealCrouchHysteresisCm` | `35.0` / `5.0` | Physical crouch threshold & jitter band (cm). |
| `SubtitlesDistance` / `SubtitlesHeight` / `SubtitlesWidth` / `SubtitlesMinDuration` | `1.25` / `-0.24` / `0.95` / `3.0` | VR subtitle placement/width (m) and minimum display duration (s); toggle subtitles in INFRA's Audio menu. |
| `SpatialAudioMode` / `SpatialAudioOcclusion` / `SpatialAudioRoomSend` | `steam_audio` / `true` / `1.0` | `steam_audio` or `native`, wall occlusion, and reverb send (`0.0`–`1.5`). |
| `PlayerHeight` / `PlayerInseam` / `BeltHeightOffsetCm` | `0` / `0` / `auto` | Belt height sizing (accepts `cm`, `in`, `ft'in"`, `m`). |
| `MeasuredEyeHeightCm` / `MeasurePlayerHeight` | `0` / `false` | Set `MeasurePlayerHeight=true` while standing to auto-measure height. |
| `ShowBatteryCounts` / `ShowFlashlightBatteryRing` | `true` / `true` | Belt battery counters & flashlight tail-cap LED ring. |
| `CameraFlashMode` | `auto` | Persisted flash mode (`auto`, `on`, `off`). |
| `BareHandPitchOffsetDeg` / `BareHandYawOffsetDeg` | `0.0` / `0.0` | Optional bare-hand-only wrist angle tweak (`±45°`, doesn't shift tools). |
| `[controller:<type>]` (`RightHand*` / `LeftHand*` / `Camera*` / `Flashlight*` / `FlashlightOverhand*` / `Phone*`) | *(profile / `0.0`)* | Saved automatically per controller type by in-game calibration. |
| `MultiThreadedRendering` / `KeepActiveInBackground` | `true` / `true` | Multi-threaded rendering & unthrottled background window. |
| `WaterReflections` / `WaterResolution` | `world` / `2048` | Water reflection mode (`world`, `full`, `cheap`) and water texture size (`512`, `1024`, `2048`; restart). |
| `VRAMOffload` / `DXVKTextureMemoryMB` | `true` / `100` | Keeps 32-bit texture RAM bounded via DXVK (`32`–`512` MB; restart). |
| `EnableDebugLog` / `DebugFingerLog` | `false` / `false` | Optional `VR/infra_vr.log` and finger log. |

</details>

---

## Troubleshooting & Bug Reports

* **Opens in a flat 2D window instead of VR:** Start **SteamVR** first, and in Steam right-click **INFRA → Properties → General** and uncheck *"Use Desktop Game Theatre while SteamVR is active"*.
* **Crash or black screen on startup (older GPU without Vulkan 1.4):** Copy `optional/dxvk-2.7.1/dxvk_d3d9.dll` over `<INFRA>/bin/dxvk_d3d9.dll` (and `<INFRA>/infra/bin/dxvk_d3d9.dll` if present).
* **Custom DXVK / Legacy drivers without Vulkan 1.3 (e.g. NVIDIA 3D Vision `425.31`/`452.06` — experimental, untested on legacy drivers):** Place any `ID3D9VkInteropDevice`-compatible DXVK DLL (see [`tools/dxvk-sarek/`](tools/dxvk-sarek/README.md) for the experimental Vulkan 1.1/1.2 DXVK-Sarek build kit) at `<INFRA>/VR/dxvk_d3d9.dll` — it automatically takes precedence over `bin/dxvk_d3d9.dll` and is preserved across mod updates.
* **First-load shader stutters:** In Steam, enable **Settings → Shader Pre-Caching → Allow background processing of Vulkan shaders**.
* **Performance dips on older GPUs or high-res headsets:** Lower `AntiAliasing=4` (or `2`) or `WaterResolution=1024` in `VR/config.txt` and restart.
* **Reporting an issue:** Open an issue on **[GitHub Issues](https://github.com/1mannlan/Infra-VR/issues)** with your headset/controller, GPU/DXVK version, map name (`status` in console), and any logs from `<INFRA>/VR/`:
  * `VR/infra_vr_error.log` & `VR/infra_vr_crash.log` *(always created automatically on errors/crashes)*
  * `VR/infra_vr.log` *(optional: set `EnableDebugLog=true` to capture a full log)*

---

## Building from Source

Requires **Windows 10/11 (64-bit)** and **Visual Studio 2022 / 2026** (or Build Tools) with C++ x86/x64 & Windows SDK:

```powershell
powershell -ExecutionPolicy Bypass -File tools\fetch_deps.ps1   # Fetch & verify DXVK, Steam Audio & OpenVR
.\build.bat                                                     # Build Release|x86, run unit tests & stage dist\bin\d3d9.dll
```

<details>
<summary><strong>Repository Structure & Extra Commands</strong></summary>

* Verify dependencies without downloading: `powershell -ExecutionPolicy Bypass -File tools\fetch_deps.ps1 -CheckOnly`
* Validate SteamVR bindings: `powershell -ExecutionPolicy Bypass -File tools\gen_bindings.ps1 -CheckOnly`
* Package release ZIP: `.\package_release.bat`
* Code layout: `InfraVR/` (`core/`, `engine/`, `render/`, `vr/`, `hooks/`, `hands/`, `gameplay/`, `audio/`, `sdk/`), `tests/`, `tools/`, `docs/`, `dist/`.

</details>

---

## Contributing, Credits & Licenses

See [`CONTRIBUTING.md`](CONTRIBUTING.md), [`SECURITY.md`](SECURITY.md), [`LICENSE`](LICENSE) (MIT for mod code; Valve Source 1 SDK Non-Commercial License for [`InfraVR/sdk/`](InfraVR/sdk/)), and [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md).

* **Historically based on:** **[portal2vr](https://github.com/Gistix/portal2vr)** (`Gistix`, `fholger`, `vittorioromeo`) & **[l4d2vr](https://github.com/sd805/l4d2vr)** (`sd805`).
* **Uses:** **[DXVK](https://github.com/doitsujin/dxvk)**, **[source-sdk-2013](https://github.com/ValveSoftware/source-sdk-2013)**, **[OpenVR SDK](https://github.com/ValveSoftware/openvr)**, **[Steam Audio](https://github.com/ValveSoftware/steam-audio)**, **[MinHook](https://github.com/TsudaKageyu/minhook)**, plus **[VirtualFortress2](https://github.com/PinkMilkProductions/VirtualFortress2)** & **[gmcl_openvr](https://github.com/Planimeter/gmcl_openvr/)**.

## Support the Project

If you enjoy exploring Stalburg in VR, you can support development on Ko-fi:

<p>
  <a href="https://ko-fi.com/1mannlan"><img src="https://img.shields.io/badge/Ko--fi-Support%20this%20project-FF5E5B?logo=ko-fi&logoColor=white" height="28" alt="Support on Ko-fi"></a>
</p>
