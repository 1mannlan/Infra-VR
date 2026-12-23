# Security Policy

## Supported Versions

Only the active development branch (`v0.2.0-dev`) and current releases on the main repository receive security and stability fixes.

## Binary & Dependency Hardening

- **Compiler & Linker Mitigations:** `bin\d3d9.dll` is built with `/W4 /WX`, `/sdl`, `/GS` (Buffer Security Check), `/DYNAMICBASE` (ASLR), `/NXCOMPAT` (DEP), `/SAFESEH`, `/guard:cf` (Control Flow Guard), `/CETCOMPAT`, and `/PDBALTPATH:%_PDB%` (no local build path leakage). Every pull request and push verifies these PE flags via `dumpbin`.
- **SHA-256 Pinned Upstream Binaries:** Unmodified upstream binaries (`Stock-DXVK v3.1.1`/`v2.7.1`, `Steam Audio v4.8.1 phonon.dll`) are downloaded over HTTPS and verified against pinned SHA-256 hashes by [`tools/fetch_deps.ps1`](tools/fetch_deps.ps1); tracked OpenVR binaries (`v2.15.6`) are checked against pinned SHA-256 hashes as well.
- **Unmodified Game Binaries:** The installer never patches `infra.exe` or game `.vpk` archives.
- **Bounded Parsers & Pointer Validation:** VPK/WAV parsing validates chunk sizes against overflow before allocation, and Source Engine entity/vtable dereferences guard against invalid/freed pointers with `SigScanner::IsReadableMemoryRange`.

## Reporting a Vulnerability

If you discover a security issue (such as a malformed VPK/WAV parser crash, arbitrary code execution vector, or supply-chain concern in build/fetch scripts), please open a private security advisory on GitHub or contact the maintainer directly before public disclosure, including reproduction steps and affected commit/version.
