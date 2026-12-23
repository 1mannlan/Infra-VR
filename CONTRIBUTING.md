# Contributing to INFRA VR

Contributions, hardware calibration profiles, and map-specific bug reports are welcome!

## Ground Rules

- Keep all new or modified `InfraVR/` and `tests/` code compiling cleanly under MSVC **`/W4 /WX`** (`/Zc:__cplusplus /utf-8`, `/sdl`, `/guard:cf`) in both `Release|Win32` and `Debug|Win32`.
- Keep Source Engine binary RVAs centralized in [`InfraVR/engine/offsets.h`](InfraVR/engine/offsets.h) (`Offsets::ClientRva` / `Offsets::ServerRva` / `Offsets::EngineRva` and `SigScanner`-verified `Offset` members) rather than scattering raw addresses.
- Validate foreign game pointers with `SigScanner::IsReadableMemoryRange` before dereferencing.
- Never check large upstream binaries (`dxvk_d3d9.dll`, `phonon.dll`, release archives) into Git; update [`tools/fetch_deps.ps1`](tools/fetch_deps.ps1) with SHA-256 verification instead.
- Never commit build artifacts (`Debug/`, `Release/`), personal `VR/config.txt` overrides, or debug logs.

## Workflow

1. Fetch & verify external binaries:
   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\fetch_deps.ps1
   ```
2. Build and run unit tests in both `Release|x86` and `Debug|x86`:
   ```powershell
   msbuild InfraVR.sln /p:Configuration=Release /p:Platform=x86 /m /v:minimal
   .\Release\InfraVR_Tests.exe
   msbuild InfraVR.sln /p:Configuration=Debug /p:Platform=x86 /m /v:minimal
   .\Debug\InfraVR_Tests.exe
   ```
3. If you touch SteamVR action manifests or bindings in [`tools/gen_bindings.ps1`](tools/gen_bindings.ps1), regenerate and validate:
   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\gen_bindings.ps1
   powershell -ExecutionPolicy Bypass -File tools\gen_bindings.ps1 -CheckOnly
   ```
4. If you submit calibrated controller grip offsets (`RightHand*` / `LeftHand*`) for [`dist/VR/controller_profiles.txt`](dist/VR/controller_profiles.txt), mention the exact OpenVR controller type string (`oculus_touch`, `vive_controller`, etc.) and headset used to calibrate.
