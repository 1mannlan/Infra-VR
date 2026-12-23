# INFRA Binary Signatures, Offsets & VTable Notes

All binary offsets used by Infra-VR are centralized in [`InfraVR/engine/offsets.h`](../InfraVR/engine/offsets.h):
* Required and optional function signatures are verified at startup by `SigScanner::VerifyOffset()`.
* Fixed module RVAs and global pointers live inside `Offsets::ClientRva`, `Offsets::ServerRva`, and `Offsets::EngineRva` so zero raw module addresses are scattered across gameplay, hand, or hook files.

## Verified Signatures (`InfraVR/engine/offsets.h`)

| Name | Module | Fallback RVA | Status |
| :--- | :--- | :---: | :--- |
| `RenderView` (`CViewRender::RenderView`) | `client.dll` | `0x198E90` | Pattern-verified (`ret 16`) |
| `CalcViewModelView` | `client.dll` | `0x1EA9E0` | Pattern-verified |
| `CreateMove` | `client.dll` | `0x0A4910` | Pattern-verified |
| `CHudCrosshair_ShouldDraw` | `client.dll` | `0x0F6500` | Pattern-verified |
| `GetFOV` / `GetDefaultFOV` / `GetViewModelFOV` | `client.dll` | `0x1E4800` / `0x1B2880` / `0x1E6400` | Pattern-verified |
| `UpdateFlashlight` | `client.dll` | `0x1B3BE0` | Pattern-verified |
| `ClientEyeAngles` / `ClientEyePosition` | `client.dll` | `0x1E46C0` / `0x2154F0` | Pattern-verified |
| `ClientCameraThink` | `client.dll` | `0x1AE7B0` | Pattern-verified |
| `ShouldUsePhonePause` | `client.dll` | `0x1BDB30` | Optional pattern (direct validated call) |
| `ViewModelShouldDraw` | `client.dll` | `0x059180` | Pattern-verified |
| `ClientFindUseEntity` | `client.dll` | `0x1C9430` | Pattern-verified |
| `CameraShouldFlash` / `CameraOnPhotoTaken` / `CameraFlashlightUpdateLight` | `client.dll` | `0x1ADFF0` / `0x1ADDA0` / `0x1AEAD0` | Pattern-verified |
| `VGuiScreenGetCursorPos` / `FindVGuiScreenUnderCursor` | `client.dll` | `0x08FDD0` / `0x090BA0` | Pattern-verified |
| `DrawViewModels` / `CameraScreenOnTick` / `CloseCaptionProcess` | `client.dll` | `0x198820` / `0x1DAA60` / `0x0F1680` | Optional pattern |
| `RenderGlowEffects` / `ComputeShadowDepthTextures` | `client.dll` | `0x0E14E0` / `0x0AF120` | Optional pattern (stereo glow clamp & shadow-depth reuse) |
| `DetermineWaterRenderInfo` / `WaterReflectionViewDrawInternal` / `WaterRefractionViewDrawInternal` | `client.dll` | `0x18CC90` / `0x197FE0` / `0x1981B0` | Optional pattern (stereo water mode & pass profiling) |
| `ProcessUsercmds` | `server.dll` | `0x1453C0` | Pattern-verified |
| `CBaseEntity_entindex` / `EyePosition` / `EyeAngles` / `GetOwner` | `server.dll` | `0x0D6B40` / `0x34D7E0` / `0x0D78F0` / `0x0AD450` | Pattern-verified |
| `Weapon_ShootPosition` / `UpdateObject` / `UpdateObjectVM` | `server.dll` | `0x34BBC0` / `0x3A9820` / `0x3AB320` | Pattern-verified |
| `HandsItemPostFrame` | `server.dll` | `0x2964B0` | Pattern-verified |
| `GrabControllerSetTargetPos` / `GetCarryVerticalOffset` / `GetCarryDistance` | `server.dll` | `0x3A7610` / `0x3A82B0` / `0x3A8420` | Pattern-verified |
| `FindUseEntity` | `server.dll` | `0x2BF390` | Pattern-verified |
| `CameraPrimaryAttack` / `CameraSecondaryAttack` / `CameraItemPostFrame` | `server.dll` | `0x28DAF0` / `0x28DE20` / `0x28E0F0` | Pattern-verified |
| `FlashlightHideThink` / `ReloadFlashlight` | `server.dll` | `0x29E9E0` / `0x2A1B90` | Pattern-verified |
| `S_SpatializeChannel` / `MIX_*` / `S_FreeChannel` / `CSosOpStack_Execute` | `engine.dll` | `0x0042F0` .. `0x04F0E0` | Pattern-verified (see all 9 audio symbols below) |

### Audio Engine Signatures (`engine.dll`)

| Name | Fallback RVA | Role |
| :--- | :---: | :--- |
| `AudioDevice_Mix8Mono` | `0x0042F0` | Mono 8-bit PCM sample capture hook |
| `AudioDevice_Mix16Mono` | `0x004490` | Mono 16-bit PCM sample capture hook |
| `AudioDevice_SpatializeChannelLegacy` | `0x004690` | Legacy 3D channel direction capture |
| `AudioDevice_SpatializeChannelOpStack` | `0x005950` | Sound operator stack 3D direction capture |
| `S_SpatializeChannel` | `0x014E30` | Outer spatialization context capture |
| `MIX_ScaleChannelVolume` | `0x02D600` | Channel volume scaling helper |
| `S_FreeChannel` | `0x02EEF0` | Channel slot release cleanup hook |
| `MIX_MixChannelsToPaintbuffer` | `0x02F050` | Per-channel Steam Audio HRTF & room mix detour |
| `CSosOpStack_Execute` | `0x04F0E0` | Sound operator stack execution dispatch |

## Centralized Module RVAs (`Offsets::ClientRva` / `Offsets::ServerRva` / `Offsets::EngineRva`)

* **`Offsets::ClientRva`:** `GetOwningWeapon` (`0x015FE0`), `RemoveEffects` (`0x015F90`), `SetWeaponModel` (`0x016630`), `SendViewModelMatchingSeq` (`0x0166C0`), `SetLocalOrigin` (`0x0331E0`), `SetLocalAngles` (`0x0332C0`), `CalcAbsolutePosition` (`0x037B30`), `UpdateVisibility` (`0x03BB30`), `GetViewModel` (`0x055260`), `CalcNearestPoint` (`0x0B7990`), `ViewFadeColorImmediate` (`0x186833`), `ViewFadeBlendImmediate` (`0x186878`), `DrawViewModelsCamRtSkip` (`0x198872`), `IsUseCandidateValid` (`0x1C8AF0`), `PanelFindChildByName` (`0x3B2DB0`), `CameraWeaponVtable` (`0x4DAFB4`), `HandsWeaponVtable` (`0x4DDDF4`), `PhoneWeaponVtable` (`0x4DFB1C`), `CameraRTManagerGlobal` (`0x5F846C`), `GlobalVars` (`0x5E5704`), `ClientShadowMgrGlobal` (`0x5E5E4C`), `BaseModPanelGlobal` (`0x6D987C`), `MDLCacheGlobal` (`0x70DF6C`).
* **`Offsets::ServerRva`:** `NetworkStateChanged` (`0x00FCE0`), `RemoveEffects` (`0x0100E0`), `ResetSequenceInfo` (`0x09D540`), `GetActiveWeapon` (`0x0AA280`), `GetWeapon` (`0x0AA2B0`), `RemoveAmmoByName` (`0x0AA350`), `GetAmmoCountByName` (`0x0AA480`), `SetWeaponVisible` (`0x0B0D20`), `CalcAbsolutePosition` (`0x0B99E0`), `PrecacheModel` (`0x0C7ED0`), `AddEffects` (`0x0CB6B0`), `SetContextThink` (`0x0CC250`), `GetViewModel` (`0x1B36C0`), `StopInfraUseController` (`0x295380`), `GetInfraUseController` (`0x29EC80`), `SendFlashlightAnim` (`0x2A0830`), `OnFlashlightTurnedOff` (`0x2A1460`), `UpdateFlashlightSkin` (`0x2A14C0`), `ActivateFlashlightBoost` (`0x2A3070`), `CameraReload` (`0x2B71A0`), `ReloadFlashlightGatePatch` (`0x2B71AC`), `CameraFinishReload` (`0x2B7B70`), `HasSuperFlashlight` (`0x2BE760`), `IsFlashlightBoosted` (`0x2BE770`), `GetFlashlightBattery` (`0x2BF350`), `GrabUpdateObjectMinDistPatch` (`0x3A9F80`), `GrabUpdateObjectPlayerRadPatch` (`0x3AA00D`), `CameraWeaponVtable` (`0x5B67FC`), `HandsWeaponVtable` (`0x5BAA5C`), `PhoneWeaponVtable` (`0x5BE25C`), `GlobalEntityList` (`0x690770`), `PhysicsEnvironment` (`0x793C1C`), `UseDotFallbackGlobal` (`0x7D4DAC`), `UseRangeFallbackGlobal` (`0x7D4EB4`).
* **`Offsets::EngineRva`:** `UpdateMouth` (`0x02ECF0`), `SoundServices` (`0x40A170`), `DemoPlayer` (`0x40CBF0`), `PaintedTime` (`0x428940`), `SoundOpSystem` (`0x428D70`), `Channels` (`0x428F70`), `PaintBuffers` (`0x479730`), `AudioDevice` (`0x4B9B5C`).

## Runtime-Restored Binary Byte Patches (`Hooks::Hooks()`)

* `DrawViewModels_CamRT_Skip` (`client.dll` `Offsets::ClientRva::DrawViewModelsCamRtSkip`): skips uncropped `_rt_CameraWeapon` copy so `dDrawViewModels` copies an aspect-matched crop on Eye 1 only.
* `CGrabController::UpdateObject_MinDist` (`server.dll` `Offsets::ServerRva::GrabUpdateObjectMinDistPatch`): zeros minimum hold distance clamp for natural 1:1 VR prop carrying.
* `CGrabController::UpdateObject_PlayerRad` (`server.dll` `Offsets::ServerRva::GrabUpdateObjectPlayerRadPatch`): bypasses flatscreen player-radius pushout during 1:1 VR hold.
* `CBaseInfraWeapon::Reload_FlashlightGate` (`server.dll` `Offsets::ServerRva::ReloadFlashlightGatePatch`): relaxes reload gating while holding VR tools.
*(All 4 patches verify original instruction bytes via `SafePatchSite` with `restoreOnDestruct=false` and are restored explicitly in `Hooks::ShutdownAndDrain()` — or disarmed via `SafePatchSite::Disarm()` when detours cannot drain — so `DLL_PROCESS_DETACH` never runs unsafe restores under the OS loader lock. In addition, `InfraVR/engine/memstack_patch.h` permanently expands two `materialsystem.dll` `CMemoryStack` immediate budgets at RVAs `0x28129` and `0xDDB9` once after opcode verification.)*

## Binary-Verified VTable & Field Offsets (`INFRA` x86 Binaries)

1. **VTable slot indices (INFRA Source 2013 branch):**
   * `CViewRender::RenderView` is detoured directly via `Offsets::RenderView` (`client.dll+0x198E90`, 4 stack arguments `ret 16`); `VEngineRenderView013` `vtable[6]` is `SetColorModulation` (`ret 4`) and is not `RenderView`.
   * `IBaseClientDLL`: `ClientShutdown` (`vtable[4]`), `LevelInitPreEntity` (`vtable[5]`), `LevelShutdown` (`vtable[8]`).
   * `ISurface` (`vguimatsurface.dll`): `IsCursorVisible` (`vtable[56]`), `IsCursorLocked` (**`vtable[107]`**, `+0x1AC`, 0 args — slot `106` is `UnlockCursor` / `LockCursor`), `DrawPanelIn3DSpace` (**`vtable[164]`**, `+0x290`, `0xC830` — calls `VPanel::Client()->PaintTraverse(true, false)` directly, bypassing `IPanel::PaintTraverse` for 3D `C_VGuiScreen` panels such as `infra_phone`).
   * `IPanel` (`vgui2.dll` `VPanelWrapper`): `IsMouseInputEnabled` (**`vtable[34]`**, `+0x88`), `Solve` (**`vtable[35]`**, `+0x8C`), `PaintTraverse` (`vtable[41]`, `+0xA4` — 2D HUD panels only; 3D `C_VGuiScreen` panels bypass it via `DrawPanelIn3DSpace`).
   * `IMaterial` (`materialsystem.dll` `CMaterial` vtable `0x92C5C`): `FindVar` (`vtable[11]`), `SetMaterialVarFlag` (`vtable[29]`, requires `FindVar("$flags")` precache first), `Refresh` (`vtable[37]`), `IsTranslucentUnderModulation` (`vtable[46]`), `CallBindProxy` (`vtable[52]`), `RefreshPreservingMaterialVars` (**`vtable[53]`**, `+0xD4`, `0x04280` — `CheckProxyReplacement` is absent in INFRA), `WasReloadedFromWhitelist` (`vtable[54]`, `+0xD8`), `GetReferenceCount` (`vtable[55]`). `CMaterialVar` (`0x962D4`): `SetFloatValue` (`+0x10`), `SetIntValue` (`+0x14`), `SetVecValue` (`+0x34`), `IsDefined` (`+0x48`), `SetUndefined` (`+0x4C`), `GetIntValueInternal` (`+0x6C`), `GetFloatValueInternal` (`+0x70`).
   * `IMaterialSystem::GetBackBufferDimensions` (`vtable[33]`), `IMaterialSystem::Lock` (`vtable[115]`, reentrant), `IMaterialSystem::Unlock` (`vtable[116]`), `IVModelRender::DrawModelExecute` (`vtable[19]`, invoked synchronously on the main thread from `CModelRender::DrawModelEx` `engine.dll+0xE4FFC`), `IInputSystem::GetCursorPosition` (`vtable[45]`), `IMatRenderContext::DepthRange` (`vtable[11]`), `IMatRenderContext::FlipCullMode` (`vtable[41]`), `IVModelInfo` (`GetStudiomodel` `vtable[30]`, `FindOrLoadModel` `vtable[41]`, `GetCacheHandle` `vtable[42]`), `IMDLCache` (`MDLCache004`: `GetHardwareData` `vtable[14]`, `BeginLock` `vtable[30]`, `EndLock` `vtable[31]`).
   * `C_BaseEntity` (`client.dll`, `InfraVR/sdk/sdk.h`): `IsPlayer()` at **`vtable[149]`**, `IsNPC()` at **`vtable[152]`** (used by `CHandWorldPropTraceFilter::ShouldHitEntity`).
   * `VEngineCvar007::FindVar` (`vstdlib.dll`): non-const `FindVar` is at **`vtable[15]`** (verified at runtime against `"sv_cheats"`, probing `{ 15 }` on `VEngineCvar007` and `{ 12, 13 }` on legacy `VEngineCvar004`).
2. **Engine / Struct Offsets:**
   * `CGlobalVarsBase::maxEntities`: **`+0x50`** on `server.dll` `gpGlobals` (verified at `engine.dll+0x1256BC` and `server.dll+0x3329D4`; `+0x14` is `maxClients`, `+0x54` is `serverCount`).
   * `CViewVectors` (`client.dll`): stand view Z `= 64.0f`, duck view Z `= 28.0f` (`delta = 36.0f` used by `RealCrouch`).
   * `Offsets::EngineRva::DemoPlayer` (`engine.dll+0x40CBF0`) / `CDemoPlayer` `vtable[87]` (`+0x15C`, `engine.dll+0x73110` playback rate accessor): already multiplies by `host_timescale`, so `VRAudio::GetHostTimescale()` assigns `scale = demoRate` rather than multiplying twice.
   * `C_BasePlayer` / `CInfraPlayer` entity offsets (`0x1668`, `0x1708` vehicle handle, `0x1738`, `0x182C..0x18A5` camera/flashlight/document states, `0x14D8..0x14FC` view/punch angles) — verify against `DataDescMap` / `RecvTable` on INFRA binary updates.
