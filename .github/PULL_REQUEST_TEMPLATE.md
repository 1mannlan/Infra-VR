## Summary
<!-- Briefly describe what this PR changes and why. -->

## Type of Change
- [ ] Bug fix
- [ ] Feature / ergonomics improvement (new features opt-in / OFF by default)
- [ ] Controller profile / SteamVR bindings
- [ ] Documentation / CI / build tooling

## Verification Checklist
- [ ] `powershell -ExecutionPolicy Bypass -File tools\fetch_deps.ps1 -CheckOnly` passes
- [ ] `powershell -ExecutionPolicy Bypass -File tools\gen_bindings.ps1 -CheckOnly` passes
- [ ] `InfraVR.sln` builds with 0 warnings/errors (`/W4 /WX`) in `Release|x86` and `Debug|x86`
- [ ] `.\Release\InfraVR_Tests.exe` and `.\Debug\InfraVR_Tests.exe` report 0 failed tests
- [ ] Tested on real VR hardware (state headset/controllers) or offline unit-tested where applicable
