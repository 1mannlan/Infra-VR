# Changelog

All notable changes to **INFRA VR** are listed here.

## [0.2.0]

### Highlights
- **Major CPU Performance Boost & Jitter Fix ([#1](https://github.com/1mannlan/Infra-VR/issues/1)):** Significantly improved performance in CPU-heavy scenes like the **Water Treatment** plant (nearly doubling FPS under CPU bottlenecks via reused stereo shadow maps, optimized water reflections, and lower main-thread overhead) and eliminated head-tracking/framedrop jitter during CPU spikes.
- **Standard DXVK & 2D Fallback:** Now uses standard **DXVK `v3.1.1`** instead of a custom fork (with an optional **`v2.7.1`** option for older GPUs), warns on Multi-GPU mismatches, and falls back to normal 2D mode when SteamVR isn't running.
- **Simpler Inventory Setting (`InventoryMode`):** Replaced 3 old belt/reload options with a single setting: **`holster`** (default waist belt, no button conflicts) or **`classic`** (button equip & quick reload).
- **New Hand, Tool & Belt Calibration:**
  - **Belt Height (`L3 + R3`, `0.8s`):** Sets your waist belt height in one step while keeping the belt visible when looking down.
  - **Visible 3D Controller Models & Hand/Tool Alignment (`Grip + A/X`, `1.0s` on the opposite hand):** Displays translucent 3D models of your real SteamVR controllers during calibration so you can first align each hand roughly to the controller grip and then fine-tune by touching fingertips together (release/press **A** to preview live). Includes pre-calibrated default profiles for both **Valve Index (`[knuckles]`)** and **Meta Quest 3 (`[oculus_touch]`)**, and saves custom offsets per controller type in `[controller:<type>]` sections for bare hands, **Camera**, **Flashlight** (both underhand and overhand grip), and **Smartphone** (existing `v0.1.0` top-level offsets migrate automatically).
  - **Improved Hand Alignment & Mirror Panel (`B` / Vive & WMR Stick/Trackpad Click while calibrating bare hands, `Left + Right Grip` in the pause menu, or `F9`):** Floating 3D panel showing your active controller type, live Left-vs-Right position/angle offset gauges, a toggle for the translucent 3D controller models (**`Controllers: ON/OFF`**), and laser-pointer buttons to mirror, average, undo, or reset the active controller (`Mirror L → R`, `Symmetrize 50/50`, `Mirror R → L`, `Undo`, `Reset`).
- **VR Subtitles & Physical Crouching (ON by default):**
  - **VR Subtitles:** Always active whenever closed captions are enabled in INFRA's in-game Audio menu — renders readable head-tracked captions with adjustable placement (`SubtitlesDistance` / `SubtitlesHeight` / `SubtitlesWidth`) and minimum display time (`SubtitlesMinDuration=3.0`).
  - **Physical Crouching (`RealCrouch=true`):** Duck in real life to crouch in-game (stick crouch still works; set `RealCrouch=false` in `VR/config.txt` if playing seated).
- **New Optional Settings (OFF by default in `VR/config.txt`):**
  - **Hand-Directed Movement (`MoveRelativeTo=hand`):** Walk where your controller points instead of where you look.
  - **Touch-to-Open Doors (`TouchToOpenDoors=true`):** Doors now open/close with **Grip** by default to avoid accidental bumps; set `true` to re-enable open-hand door touch.
  - **Bloom & Tonemapping (`VRPostProcessing=true`):** Optional Source post-processing in VR.
  - **Skip VR Startup Intro (`SkipIntro=true` or `-skipvrintro`):** Skips the 3D VR startup splash sequence to jump straight to the menu/game.
  - **Desktop Mirror Framing (`MirrorFill=false`):** Keeps the desktop mirror centered with black bars instead of stretching (set `true` to fill/crop).
- **Fixed Left-Handed Mode (`LeftHanded=true`) & Flash Settings:** Fully fixed since `v0.1.0` — camera LCD and 3D smartphone screens stay rigidly locked to the mirrored devices across all hand rotations, the flashlight beam aligns 1:1 with the rendered lens, and triggers, trackpads, phone touch, and face buttons (**Left B/Y** = Pause/Phone & Back, **Left A/X** = Menu Confirm / Classic Camera, **Right B** = Flashlight Flip/Equip, **Right A** = Camera Zoom) mirror cleanly while keeping standard movement/turn sticks (**Left Stick** = Move + **`L3`** Sprint, **Right Stick** = Turn/Jump/Crouch + **`R3`** Flash Mode). Also remembers your `CameraFlashMode` between sessions and prevents flash glare through solid walls.

> For step-by-step calibration instructions, see [README.md](README.md#calibration).

### Breaking Changes (`v0.1.0` → `v0.2.0`)
- **SteamVR Controller Bindings:** Updated action sets and removed all double-click bindings to fix button conflicts. **Reset or re-select the default INFRA VR bindings in SteamVR after upgrading.**
- **Config Cleanup:**
  - `InventoryMode=holster | classic` replaces `BatteryInventoryMode`, `BeltHolsterEnabled`, and `AllowQuickReload` (wrist battery slots were removed). Old `v0.1.0` keys are no longer read — set `InventoryMode=classic` in `VR/config.txt` if you want button controls.
  - Per-tool offsets (`Camera*`, `Flashlight*`, `FlashlightOverhand*`, `Phone*`) replace `ViewmodelPosCustomOffset*` / `ViewmodelAngCustomOffset*`.
  - Removed **DSOAL** (`SpatialAudioMode=dsoal`) in favor of **Steam Audio** or `native`, plus legacy `ShowHands`, `6DOF`, `AimMode`, `CalibrationMode`, and `EnableProfilerHotkey` (`F12` profiler) keys.
- **Calibration Shortcuts:** Belt height is now **`L3 + R3` (`0.8s`)**; hand/tool calibration is now **`Grip + A/X` (`1.0s`)** on the opposite controller.

### More Changes

#### Gameplay & Controls
- **Updated Controller Layouts:** Rebuilt default bindings for Quest/Touch, Valve Index, Vive Wands, Vive Cosmos, WMR, and HP Reverb G2, separating Camera Zoom from Quick Reload and unifying `MenuConfirm` (**A** / **Right Trackpad Click**).
- **Cleaner Bare Hands:** Bare hands now use a symmetrical hand model with optional `BareHandPitchOffsetDeg` / `BareHandYawOffsetDeg` wrist fine-tuning that doesn't affect held tools.
- **Better Input Isolation:** Pause/phone menu clicks and tool actions are blocked while calibrating; accidental button clicks right after grabbing or closing menus are prevented.
- **Loose Batteries in Hand:** Grabbing batteries from the waist belt now puts properly scaled loose batteries in your hand (**3 D-cells stacked end-to-end** for the flashlight, **2 AA-cells side-by-side** for the camera) instead of full blister packs.
- **Grip-to-Toggle Doors by Default:** Open-hand door touch is now off by default (`TouchToOpenDoors=false`) so doors don't accidentally open or close when brushing past them — use **Grip** to toggle doors, or set `TouchToOpenDoors=true` in `VR/config.txt`.
- **Easier Keypads & Small Pickups ([#1](https://github.com/1mannlan/Infra-VR/issues/1)):** Restored INFRA's native keypad button highlight, kept the index finger firm when pressing buttons (including while holding **Grip** to point on Quest/Touch controllers), shortened the pull-back distance for fast repeated presses, and allowed clicking targeted buttons with your bare hand's Trigger. Small items inside drawers and cabinets are also easier to grab over the surrounding container.
- **Raft, Vehicles & In-Game Computers ([#1](https://github.com/1mannlan/Infra-VR/issues/1)):** Fixed vehicle/raft riding and seated camera behavior (clean recentering, smooth yaw rotation with the raft, head-in-wall fade disabled while seated, reliable vehicle exit) and fixed in-game computer terminals (clean fingertip-laser aiming across all controllers, working clicks, arrow keys, and clean exit, including 2D computer screens).

#### Visuals, Audio & Performance
- **Major CPU Performance Boost, Rendering & Frame Pacing ([#1](https://github.com/1mannlan/Infra-VR/issues/1)):** Significantly cut main-thread CPU overhead in prop- and water-heavy areas like the **Water Treatment** plant (nearly doubling FPS in CPU-bound scenes), reused shadow depth maps across both eyes, fixed head-tracking prediction and frame timing to eliminate double-image flicker and jitter during CPU bottlenecks, fixed periodic stutters on VR hands, raised default **`AntiAliasing`** from `4×` to **`8×`**, added `DXVKTextureMemoryMB` and `MaxEyeResolution` (raised from `3584` to `4096` default for high-res headsets), fixed high-resolution VR glow outlines, and enabled Alpha-to-Coverage (ATOC) on MSAA eye & water targets to smooth grates/fences/foliage.
- **Sharper, Faster Water Reflections (`WaterReflections` / `WaterResolution`):** Added `WaterReflections=world | full | cheap` (default `world` cuts CPU spikes around large water basins while keeping live scenery reflections) and `WaterResolution=2048`, fixed stereo reflection lag/drift when turning your head, and enabled up to **8× MSAA** on water to stop shimmering pool edges.
- **Fixed VR Hand Lighting & Shading:** Fixed broken VR hand lighting/lightwarp shading that often caused hands to shimmer brightly and look overly glossy or metallic in dark areas (such as the raft tunnel) and after level transitions, and stopped mod textures from replacing original UI files.
- **Steam Audio 4.8.1:** Cleaner live switching between `steam_audio` and `native`, plus more reliable occlusion, reverb, and lip-sync.

#### Bug Fixes
- Fixed `LeftHanded=true` issues from `v0.1.0`: camera LCD and 3D smartphone screen offset/rotation drift, flashlight beam pointing left of the barrel, and unmirrored Pause/Menu/Zoom/Flip face buttons.
- Fixed 2D submenu clicks double-firing `Enter`, phantom clicks when closing submenus, and broken 3D smartphone screen touch.
- Fixed waist belt items and holster rings flickering when looking straight down.
- Fixed rapid camera spinning on `point_viewproxy` rides (e.g. Chapter 3 raft) caused by view-angle feedback.
- Fixed opening the pause/phone menu dropping held valves or breaking hand-to-hand object transfers.
- Fixed incorrect VR hand lighting (bright metallic/glossy shimmer in dark tunnels such as the raft section and after level loads) and occasional culling pop-in in VR.
- Fixed crashes during level transitions and save loads, MSAA breaking after Alt+Tab, lost orientation on brief tracking dropouts, and crashes/hangs on game exit.

#### Under the Hood & Installer
- Cleaned up and reorganized the codebase, updated **MinHook 1.3.4** and **OpenVR 2.15.6**, and made debug logging opt-in (`EnableDebugLog=false`) while keeping crash/error logs always on.
- Improved `install_vr.bat`, `start_infra_vr.bat`, and `uninstall_vr.bat` (safer backups, preserves DXVK `v2.7.1` if installed) and added automated tests and CI checks.

## [0.1.0] - Initial Release
- Initial playable 6DOF OpenVR + DXVK Vulkan release for INFRA.
