# DXVK-Sarek (Vulkan 1.1 / 1.2) Optional Build for INFRA VR *(Experimental / Untested)*

> [!WARNING]
> **Experimental / Untested on Legacy Drivers:** This Vulkan 1.1/1.2 DXVK-Sarek build has been verified locally for `ID3D9VkInterop*` COM compatibility on modern Vulkan hardware, but is **untested on actual legacy drivers** (such as NVIDIA 3D Vision `425.31`/`452.06`). Please report results (along with `VR/infra_vr_error.log` if anything fails) in a GitHub Issue.

INFRA VR's bundled **Stock DXVK `v3.1.1`** requires **Vulkan 1.4**, and the included `optional/dxvk-2.7.1/` fallback requires **Vulkan 1.3**.

If you are running an older GPU or legacy graphics driver that only supports **Vulkan 1.1 or 1.2** — for example:
* **NVIDIA 3D Vision** drivers (`425.31` = Vulkan 1.1, `452.06` = Vulkan 1.2)
* Older **NVIDIA Kepler (GTX 600/700)**, **AMD GCN 1–3**, or older **Intel** GPUs

you can try this patched **`DXVK-Sarek v1.15.0`** build, which backports the `ID3D9VkInterop*` COM interfaces required by INFRA VR onto a Vulkan 1.1/1.2 DXVK base.

> [!NOTE]
> Because `ID3D9VkInteropDevice` / `ID3D9VkInteropTexture` is a stable COM ABI (unchanged since DXVK 2.0), a single `dxvk_d3d9.dll` build keeps working across future INFRA VR updates without needing to be rebuilt.

---

## Option 1: Install a Custom / Test `dxvk_d3d9.dll`

If you received a prebuilt test `dxvk-sarek-v1.15.0-vk11-interop.zip` (or built one yourself below):

1. *(Optional)* Verify `dxvk_d3d9.dll` against `SHA256SUMS.txt` included in the ZIP.
2. Extract **`dxvk_d3d9.dll`** into your INFRA installation folder *(**do NOT rename it to `d3d9.dll`** — leave INFRA VR's own `bin\d3d9.dll` untouched!)*:
   * **Recommended (`VR/dxvk_d3d9.dll` override — `dev` / post-`v0.2.0` builds, survives all future mod updates):**
     Copy `dxvk_d3d9.dll` to:
     ```text
     <INFRA>\VR\dxvk_d3d9.dll
     ```
     *(right next to `<INFRA>\VR\config.txt`)*. INFRA VR automatically loads this file before `bin\dxvk_d3d9.dll`.
   * **On unmodified `v0.2.0` releases (before the `VR\dxvk_d3d9.dll` override was added):**
     Copy `dxvk_d3d9.dll` over `<INFRA>\bin\dxvk_d3d9.dll` **and** `<INFRA>\infra\bin\dxvk_d3d9.dll` (if `infra\bin\` exists). Launch via Steam or `start_infra_vr.bat` *(re-running `install_vr.bat` on `v0.2.0` will restore `v3.1.1`)*.
3. Start **SteamVR** and launch **INFRA** normally.

### Verifying & Reverting
* **Verify:** Set `EnableDebugLog=true` in `<INFRA>\VR\config.txt`, launch INFRA VR, and check `<INFRA>\VR\infra_vr.log` for:
  ```text
  Loaded custom DXVK override: ...\VR\dxvk_d3d9.dll
  Vulkan/OpenVR GPU match verified: ...
  ```
* **Revert to Stock DXVK (`v3.1.1` / `v2.7.1`):** Simply delete `<INFRA>\VR\dxvk_d3d9.dll` (or re-run `install_vr.bat` if you replaced `bin\dxvk_d3d9.dll`).

---

## Option 2: Build It Yourself from Source (Reproducible Docker Build)

You can reproduce the exact 32-bit `dxvk_d3d9.dll` cleanly in ~1–2 minutes without installing a local MinGW toolchain.

### Prerequisites
* **Windows 10/11 (64-bit)**
* **[Git](https://git-scm.com/)**
* **[Docker Desktop](https://www.docker.com/products/docker-desktop/)** (running in Linux container mode)

### Build Command
Run from the root of the `Infra-VR` repository:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\dxvk-sarek\build_sarek.ps1
```

What this script does:
1. Clones [`pythonlover02/DXVK-Sarek`](https://github.com/pythonlover02/DXVK-Sarek) pinned to tag **`v1.15.0`** (commit `7c76eed915ee4b9f88039adf3afd7723a5c6eea8`) with submodules into `_deps_cache\dxvk-sarek-src\`.
2. Applies the minimal patch set from `tools\dxvk-sarek\`:
   * [`0001-d3d9-add-vk-interop.patch`](0001-d3d9-add-vk-interop.patch) — Clean backport of upstream DXVK's `ID3D9VkInteropInterface`, `ID3D9VkInteropTexture` (including `D3D9Surface::QueryInterface` and `D3DERR_NOTFOUND` safety on `SYSMEM`/`NULL` textures), and `ID3D9VkInteropDevice` (100% x86 ABI parity with `InfraVR/render/dxvk_interop_defs.h`).
   * [`0002-d3d9-safe-managed-eviction.patch`](0002-d3d9-safe-managed-eviction.patch) — *(optional; skip with `-NoEvictionPatch`)* Lightmap-safe 32-bit VAS eviction + 32 MiB staging retirement triggered automatically when `d3d9.textureMemory > 0` (`VRAMOffload=true` in `VR/config.txt`).
   * [`0003-fix-env-buffer-and-qi-log-spam.patch`](0003-fix-env-buffer-and-qi-log-spam.patch) — Dynamic Win32 buffer sizing for `getEnvVar("DXVK_CONFIG")` (> 260 chars) and silences repeated `QueryInterface` log spam from `GetContainer(IID_IDirect3DTexture9)` probes.
3. Builds **only** 32-bit `src/d3d9/d3d9.dll` inside a cached `archlinux:base-devel` MinGW-w64 container (`-Denable_d3d9=true`, all other D3D frontends disabled), strips debug symbols (`~3.5 MB`), verifies that only standard Windows system DLLs are imported, and writes:
   * `_deps_cache\dxvk-sarek-out\dxvk_d3d9.dll`
   * `_deps_cache\dxvk-sarek-out\dxvk-sarek-v1.15.0-vk11-interop.zip`
   * `_deps_cache\dxvk-sarek-out\SHA256SUMS.txt`

Then copy `_deps_cache\dxvk-sarek-out\dxvk_d3d9.dll` to `<INFRA>\VR\dxvk_d3d9.dll` (or over `bin\dxvk_d3d9.dll` on `v0.2.0`).

---

## License & Attribution

* Based on **[DXVK](https://github.com/doitsujin/dxvk)** (Philip Rebohle, Joshua Ashton) and **[DXVK-Sarek](https://github.com/pythonlover02/DXVK-Sarek)** (`v1.15.0`, commit `7c76eed915ee4b9f88039adf3afd7723a5c6eea8`), licensed under the **zlib/libpng license**.
* Per clause 2 of the zlib/libpng license, binaries built with these patches are explicitly marked as modified (`ProductName: DXVK-Sarek (VkInterop Build)`) and all source modifications are published openly in this directory.
