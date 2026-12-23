# Third-Party Licenses & Attributions

**INFRA VR** builds upon several foundational open-source projects and SDKs. Their attributions and full license texts are listed below.

---

## 1. Upstream VR Projects & Inspirations

* **[portal2vr](https://github.com/Gistix/portal2vr)** by **Gistix** (with contributions from **fholger** and **vittorioromeo**) — Provided the direct architectural foundation for the Source Engine VR hook layer and DXVK D3D9-to-Vulkan stereo submission bridge. *(No standalone root license file in upstream repository; embedded DXVK components carry the zlib/libpng license and embedded Source SDK files carry the Source 1 SDK License.)*
* **[l4d2vr](https://github.com/sd805/l4d2vr)** by **sd805** — Original Source Engine OpenVR mod upon which `portal2vr` was built. *(No standalone root license file in upstream repository; embedded DXVK components carry the zlib/libpng license and embedded Source SDK files carry the Source 1 SDK License.)*
* **[VirtualFortress2](https://github.com/PinkMilkProductions/VirtualFortress2)** by **PinkMilkProductions** & **[gmcl_openvr](https://github.com/Planimeter/gmcl_openvr/)** by **Planimeter** — Early Source Engine OpenVR implementation references credited by upstream.

---

## 2. DXVK (Stock-DXVK `v3.1.1` / `v2.7.1` via `tools/fetch_deps.ps1`) — zlib/libpng License

* **Upstream Repository:** [doitsujin/dxvk](https://github.com/doitsujin/dxvk)
* **Integration:** INFRA VR chain-loads unmodified official Stock-DXVK x86 releases (`dxvk_d3d9.dll`) through a clean COM/Vulkan-interop proxy in `InfraVR/render/` rather than redistributing a forked DXVK tree.
* **Historical VR Reference:** [TheIronWolfModding/dxvk](https://github.com/TheIronWolfModding/dxvk), [DrBeef/dxvk](https://github.com/DrBeef/dxvk), [fholger/dxvk](https://github.com/fholger/dxvk), [sd805/dxvk_l4d2vr](https://github.com/sd805/dxvk_l4d2vr)

```text
Copyright (c) 2017 Philip Rebohle
Copyright (c) 2019 Joshua Ashton

This software is provided 'as-is', without any express or implied
warranty. In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.
```

---

## 3. Valve OpenVR SDK (`thirdparty/openvr/`, `dist/bin/openvr_api.dll`) — BSD 3-Clause License

* **Upstream Repository:** [ValveSoftware/openvr](https://github.com/ValveSoftware/openvr) (**v2.15.6**)

```text
Copyright (c) 2015, Valve Corporation
All rights reserved.

Redistribution and use in source and binary forms, with or without modification,
are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.

2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.

3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software
   without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES
(INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON
ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## 4. MinHook & Hacker Disassembler Engine (`thirdparty/minhook/`) — BSD 2-Clause License

* **Upstream Repository:** [TsudaKageyu/minhook](https://github.com/TsudaKageyu/minhook) (**v1.3.4**)

```text
MinHook - The Minimalistic API Hooking Library for x64/x86
Copyright (C) 2009-2017 Tsuda Kageyu.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

================================================================================
Portions of this software are Copyright (c) 2008-2009, Vyacheslav Patkov.
================================================================================
Hacker Disassembler Engine 32 C
Copyright (c) 2008-2009, Vyacheslav Patkov.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE REGENTS OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## 5. Valve Source 1 SDK (`InfraVR/sdk/`) — Source 1 SDK License (Non-Commercial)

* **Upstream Repository:** [ValveSoftware/source-sdk-2013](https://github.com/ValveSoftware/source-sdk-2013)
* **Copyright:** Copyright (c) Valve Corporation. All rights reserved.
* Distributed free of charge (non-commercial use only). See [`InfraVR/sdk/LICENSE.txt`](InfraVR/sdk/LICENSE.txt) and [`InfraVR/sdk/thirdpartylegalnotices.txt`](InfraVR/sdk/thirdpartylegalnotices.txt) (packaged in release ZIPs as `SOURCE_SDK_LICENSE.txt` and `thirdpartylegalnotices.txt`) for full license terms and required third-party notices.

---

## 6. Valve Steam Audio (`thirdparty/steamaudio/`, `phonon.dll` via `tools/fetch_deps.ps1`) — Apache License 2.0

* **Upstream Repository:** [ValveSoftware/steam-audio](https://github.com/ValveSoftware/steam-audio)
* **Version:** 4.8.1
* **Copyright:** Copyright 2017–2023 Valve Corporation.
* **License:** **Apache License, Version 2.0** (full text in [`thirdparty/steamaudio/LICENSE`](thirdparty/steamaudio/LICENSE), <https://www.apache.org/licenses/LICENSE-2.0>; packaged as `STEAM_AUDIO_APACHE_2.0_LICENSE.txt`).
* **Bundled Third-Party Notices:** `phonon.dll` embeds third-party libraries (including Intel IPP, FFTS, PFFFT, and MySOFA) whose binary redistribution notices are preserved in [`thirdparty/steamaudio/THIRDPARTY.md`](thirdparty/steamaudio/THIRDPARTY.md) (and packaged in release archives as `STEAM_AUDIO_THIRDPARTY_LICENSES.txt`).

---

## 7. INFRA Base Game Resources (`MenuScheme.res`, `CameraScheme.res`, `INFRAicons.vfont`, `player_hands.vmt`, `battery_*`, Startup Splash & Banner)

* **Owner:** Loiste Interactive Oy
* **Notice:** Derived/patched UI layout, glyph font, material (`player_hands.vmt`), single-cell battery model (`battery_aa_single.*`, `battery_d_single.*`), and startup splash/banner visual assets (`dist/VR/startup_logo_infra.png`, `dist/VR/startup_sky_*.jpg`, `docs/banner.png`) derived from and strictly for interoperability with a legitimately owned Steam copy of *INFRA*. All rights to *INFRA* assets remain with Loiste Interactive Oy.
