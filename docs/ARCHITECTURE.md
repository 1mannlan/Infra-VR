# Infra-VR v0.2.0 Architecture Overview

## High-Level Design

`Infra-VR` compiles to a single 32-bit Windows drop-in `bin\d3d9.dll` COM proxy and hook runtime, paired with unmodified upstream **Stock-DXVK** (`bin\dxvk_d3d9.dll`, default `v3.1.1` + optional `v2.7.1` fallback for older Vulkan GPUs).

```mermaid
flowchart TD
    Game["infra.exe -> shaderapidx9.dll (x86 Source Engine)"] --> Proxy["bin/d3d9.dll (InfraVR COM Proxy + Hooks)"]
    Proxy -->|"1. Init before DXVK"| OpenVR["bin/openvr_api.dll (SteamVR 2.15.6)"]
    Proxy -->|"2. Prepare video.txt & CDS hooks"| EnvSetup["Windowed Video & Display Hooks"]
    Proxy -->|"3. Fallback if no HMD"| Flat2D["2D Flatscreen Pass-Through"]
    Proxy -->|"4. Inject DXVK_CONFIG + Load"| StockDXVK["bin/dxvk_d3d9.dll (Stock DXVK 3.1.1 or 2.7.1)"]
    StockDXVK -->|"ID3D9VkInteropDevice / Texture"| Submit["Proportional-Capped Stereo Submit & Optional MirrorFill"]
    Proxy -->|"MinHook 1.3.4"| Engine["client.dll / server.dll / engine.dll / materialsystem.dll"]
    Engine --> Audio["bin/phonon.dll (Steam Audio 4.8.1 via tools/fetch_deps.ps1)"]
```

## Module Breakdown (`InfraVR/`)

* **`core/`**:
  * `version.h`: Single source of truth for semantic version constants (`INFRA_VR_VERSION_*`) bound into `InfraVR.rc`.
  * `startup.h`: Centralized `InfraVRStartup` lifecycle boundary (`EnsureLoggingAndCrashInitialized`, `EnsureVRStartupEnvironmentPrepared`, `PerformCleanShutdown`, `IsShutdownRequested`).
  * `atomic_file.{h,cpp}`: Atomic file writes (`VRFile::AtomicWriteFileW` using temp file + `FlushFileBuffers` + `MoveFileExW` with `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH`).
  * `log.{h,cpp}`: Opt-in `VR\infra_vr.log` diagnostics (`EnableDebugLog=false` default, or `INFRA_VR_LOG=1`), always-on `VR\infra_vr_error.log` for critical startup/proxy errors, path traversal confinement (`ResolveGameRelativePathW`), phase tracking, and dedicated `VR\infra_vr_crash.log` output on unhandled SEH faults.
  * `crash_handler.{h,cpp}`: Structured SEH traceback logger reporting `Module + RVA` and relative crash offsets.
  * `vr_config_bounds.h`, `config.{h,cpp}`: Single source of truth for `VR\config.txt` keys and bounds (`VRConfigBounds`), UTF-8 BOM handling, `NaN`/`Inf` rejection, range clamping, explicit `(0,0,0)` calibration preservation, per-controller `[controller:<type>]` calibration sections, `MeasuredEyeHeightCm`, `BareHandPitch/YawOffsetDeg`, `InventoryMode`, `WaterReflections`, `WaterResolution`, `TouchToOpenDoors`, and non-locking `controller_profiles.txt` fallback.
  * `vr_math.h`, `hand_mirror_math.h`, `calibration_logic.h`, `finger_hysteresis.h`, `seqlock.h`, `hook_util.h`: Shared geometry helpers (`VRMath::Quat4`/`Mat3ToQuat`/`QuatSlerp`, `AngleToQuaternion`, `OrthonormalizeControllerBasis`, `SmoothStepRange`, `IsFiniteMatrix3x4`), bare-hand symmetry mirroring & overlay ray-quad geometry (`VRHandMirror` supporting both `v_phone.mdl` and fallback `v_camera`/`v_light` rigs plus `LeftHanded=true`), independent belt-height and opposite-hand grip calibration state machine (`VRCalibration`), shared finger-curl hysteresis (`VRFingerHysteresis::StepFingerCurlHysteresis`), lock-free snapshot exchange (`SeqlockSlot<T>`), typed MinHook wrappers + `SafePatchSite` binary patcher, proportional eye-resolution clamping, and non-ratcheting `RealCrouch` state machine (`36.0` unit view compensation).
* **`engine/`**:
  * `sigscanner.h`, `offsets.h`, `game.{h,cpp}`: Module/interface discovery (waiting on `vguimatsurface.dll`), pattern scanner + shared `SigScanner::CachedModuleRanges`, centralized `Offsets::ClientRva` / `Offsets::ServerRva` / `Offsets::EngineRva` tables, refcounted `Game::AcquireLease()` / `Game::Lease` lifetime guard for cross-thread D3D9 access, readable memory validation (`VirtualQuery` / `SigScanner::IsReadableMemoryRange`), virtual `IClientNetworkable::GetClientClass()` lookup, and verified `CGlobalVarsBase::maxEntities` (`+0x50`).
  * `cvar.{h,cpp}`: Verified `VEngineCvar007::FindVar` lookup (slot 15) + raw float/int ConVar preservation (`WriteRawFloatAndInt`).
  * `source_entities.h` (16-bit EHANDLE decoder), `source_materials.{h,cpp}` (`PinnedMaterialSlot` and `ScopedMaterialSystemLock` via `IMaterialSystem::Lock`/`Unlock`), `source_trace.h`, `memstack_patch.h` (retry-until-patched `std::atomic` latch + loader-lock-safe immediate patcher).
* **`render/`**:
  * `d3d9_proxy.h`, `d3d9_proxy_internal.h`, `d3d9_proxy_backend.cpp`, `d3d9_proxy_bridge.cpp`, `d3d9_proxy_device.cpp`, `dxvk_interop_defs.h`, `d3d9.def`: Direct3D 9 / Direct3D 9 Ex proxy split into Stock-DXVK backend loader & exports (`d3d9_proxy_backend.cpp`), `ProxyDirect3D9Ex` + `ID3D9VkInteropDevice`/`ID3D9VkInteropTexture` bridge (`d3d9_proxy_bridge.cpp`), and COM device/swapchain wrappers + VR MSAA eye RT allocation/resolve (`ResolveEyeSurfaceIfDirty` / `ResolveAllDirtyEyeSurfaces`) + depth-stencil substitution (`ResolveDepthStencilForCurrentRt0`) + Multi-GPU adapter mismatch check (`CheckMultiGpuAdapterMismatch`) + aspect `MirrorFill` crop / `ComputeMirrorPillarboxRect` (`d3d9_proxy_device.cpp`).
  * `startup_splash.{h,cpp}`, `vpk_wav_parser.{h,cpp}`: Bounded VPK/WAV loader and splash resource lifecycle.
  * `subtitles_overlay.{h,cpp}`, `calibration_overlay.{h,cpp}`, `controller_ghost_renderer.{h,cpp}`, `screen_quad.{h,cpp}`: Always-on head-tracked closed captions overlay (toggled via INFRA's Audio menu; `Solve()` panel geometry + cached `StateBlock` alpha blit), floating 3D Calibration Studio GDI+ straight-alpha `IVROverlay` renderer (`CalibrationOverlay`) showing Left-vs-Right offset gauges and mirroring controls, and semi-transparent SteamVR 3D controller ghost renderer (`ControllerGhostRenderer`) drawn directly into both VR eyes during calibration.
* **`vr/`**:
  * `vr_session.{h,cpp}`, `vr_submit.cpp`, `vr_tracking.cpp`, `vr_input.cpp`, `vr_menu_input.cpp`, `vr_calibration_studio.cpp`, `vr_window_focus.cpp`: OpenVR lifecycle, stereo eye RT creation & DXVK texture submission (`IVRCompositor::WaitGetPoses`), semantic SteamVR Action Manifest v2 (`/actions/base` including `pose_lefthand`/`pose_righthand` actions for OpenVR SteamVR Binding UI / skeletal compatibility while `vr_tracking.cpp` reads raw poses from `IVRSystem::GetDeviceToAbsoluteTrackingPose` / `m_Poses`, `/actions/main` with `usage: "single"` and zero `"double"` button activators, and priority-layered `/actions/menu` with `nPriority=1` splitting `MenuSelect` cursor click vs. optional `MenuConfirm` Enter key), interactive 3D Calibration Studio (`vr_calibration_studio.cpp`), physical `RealCrouch` (default ON), locomotion & tool triggers, menu navigation, late-controller wake config reload, and `SetWindowSubclass` background focus keep-alive.
* **`hooks/`**:
  * `hooks_internal.h`, `hooks_manager.{h,cpp}`, `hooks_render.cpp`, `hooks_viewmodel.cpp`, `hooks_input.cpp`, `hooks_server_tick.cpp`, `hooks_client.cpp`, `hooks_ui.cpp`: Cleanly separated MinHook detours (render view, viewmodels & hand shading/interior pass, client movement & use selection, server tick & `ProcessUsercmds` state sync, `ClientShutdown`/`LevelInitPreEntity`/`LevelShutdown` client hooks, and UI hooks).
* **`hands/`**:
  * `vr_hands.h`, `hand_pose_tables.h`, `hands_internal.h`, `hands_skeleton.cpp`, `hands_poses.cpp`, `hands_collision.cpp`, `hands_finger_surface.cpp`, `hands_physics.cpp`, `hands_phone_touch.cpp`, `hands_viewmodel.cpp`: OpenVR skeletal tracking, anatomically mirrored left-handed rigs (`nextLens.flipCull` per-frame reset), palm sweep collision, per-finger surface conformation, phone touch geometry, and viewmodel bone rigging.
* **`gameplay/`**:
  * `vr_grab.h`, `grab_internal.h`, `grab_input.cpp`, `grab_carry.cpp`, `grab_carry_physics.cpp`, `grab_finger_collision.cpp`, `grab_open_hand.cpp`, `grab_open_hand_geom.cpp`: Controller 1:1 VPhysics carry/throw & release physics helpers, brush-safe open-hand physics interaction & SAT geometry/target filtering, finger contact constraints, and switch/door impulse handling.
  * `vr_camera_flash.{h,cpp}`: `WriteRawFloatAndInt` restore, INFRA client class filters, `pendingAutoBurst` DLight continuity, and solid-start line-of-sight safety guard.
  * `vr_inventory.h`, `inventory_internal.h`, `inventory_state.cpp`, `inventory_render.cpp`: Per-eye viewmodel belt UI gate, `Color_AltSlot` hover ring, and `ScopedMdlCacheLock`-guarded MDLCache world model resolution.
* **`audio/`**:
  * `vr_audio.h`, `audio_internal.h`, `vr_audio.cpp`, `audio_phonon.cpp`, `audio_hooks.cpp`: Steam Audio 4.8.1 HRTF initialization/context lifecycle, engine mixer hooks, `CONTENTS_SOLID` world-only raycast occlusion, and non-doubled `CDemoPlayer` playback rate.

## Threading & Synchronization Rules

1. **DXVK Submission Queue Lock:** Always call `AcquireSurfaceVulkanData` (`ID3D9VkInteropTexture::GetVulkanImageInfo`) **before** `LockSubmissionQueue()`, and release cleanly after `Submit`.
2. **MaterialSystem Queue & Lock Sync (`MatQueue`/`Lock`):** Under `mat_queue_mode 2`, cross-thread material/texture mutations drain the material queue safely with `ScopedMaterialSystemLock` (`IMaterialSystem::Lock` `vt[115]` / `Unlock` `vt[116]`, reentrant), while `IVModelRender::DrawModelExecute` (`vt[19]`) runs synchronously on the main thread from `CModelRender::DrawModelEx` (`engine.dll+0xE4FFC`), so `VRInventory::BeginEyeRender` updates eye state synchronously on the main thread in lockstep with `dDrawModelExecute` and `DrawEyeOverlays`.
3. **Hot-Reload:** Background `VR::WaitForConfigUpdate` writes only `m_PendingConfig`; `VR::MainThreadUpdate` applies all mutations synchronously on the game main thread via `ApplyConfigOnMainThread`.
4. **Cross-Thread Telemetry:** Render/UI/Audio threads exchange snapshots via `SeqlockSlot<T>` (`core/seqlock.h`) or guarded mutex snapshots (`VR::VRRenderSnapshot`).
5. **Setup Scripts & Dependencies:** Installer/launcher/uninstaller logic lives in [`dist/VR/infra_vr_setup.ps1`](../dist/VR/infra_vr_setup.ps1) with thin `.bat` wrappers (`install_vr.bat`, `start_infra_vr.bat`, `uninstall_vr.bat`); external binary dependencies (Stock-DXVK `v3.1.1`/`v2.7.1`, Steam Audio `v4.8.1` `phonon.dll`, and SHA-256 verification for OpenVR `v2.15.6`) are managed via [`tools/fetch_deps.ps1`](../tools/fetch_deps.ps1).
