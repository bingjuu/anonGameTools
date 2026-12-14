# NOTICE

anonGameTools
Copyright 2026 the anonGameTools authors

This product includes the third-party software listed below. Full licence texts for the release package are in its `THIRD-PARTY-NOTICES/` folder.

## In the release package

- **Qt 6.12.1** — Copyright (C) The Qt Company Ltd. and other contributors, LGPL-3.0-only. Dynamically linked and unmodified; you may replace the Qt DLLs with your own build of Qt 6.12. Source: <https://download.qt.io/official_releases/qt/6.12/6.12.1/single/>. Shipped files and Qt's own third-party code: `THIRD-PARTY-NOTICES/Qt-Copyright.txt`, `Qt-LICENSE.txt`, `Qt-third-party.txt`.
- **Microsoft Visual C++ runtime** 14.x (`msvcp140*.dll`, `vcruntime140*.dll`) — Copyright (c) Microsoft Corporation; redistributed under the Visual Studio license terms.
- **Maple Mono NF CN** 7.900 — Copyright 2022 The Maple Mono Project Authors, SIL OFL-1.1 ([`fonts/OFL.txt`](fonts/OFL.txt); `THIRD-PARTY-NOTICES/Maple-Mono-OFL.txt` in the package).

## Compiled into anonGameTools and its bridge plugins

- **nlohmann/json** 3.12.0 — Copyright (c) 2013-2025 Niels Lohmann, MIT.
- **cpp-httplib** 0.70.0 — Copyright (c) 2026 Yuji Hirose, MIT.
- **SimpleJSON** — Copyright (c) 2012-2017 Markus Göbel (Bunny83), MIT.
- **Zydis** 4.1.0 — Copyright (c) 2014-2024 Florian Bernd, Copyright (c) 2014-2024 Joel Höner, MIT ([`third_party/zydis/LICENSE`](third_party/zydis/LICENSE)).
- **AsmJit** 1.21.0 — Copyright (c) 2008-2025 Petr Kobalicek, Zlib ([`third_party/asmjit/LICENSE.md`](third_party/asmjit/LICENSE.md)).
- **AsmTK** — Copyright (c) 2016 Petr Kobalicek, Zlib ([`third_party/asmtk/LICENSE.md`](third_party/asmtk/LICENSE.md)).
- **MinHook** 1.3.4 (including HDE32/HDE64) — Copyright (C) 2009-2017 Tsuda Kageyu; portions Copyright (c) 2008-2009 Vyacheslav Patkov, BSD-2-Clause ([`third_party/minhook/LICENSE.txt`](third_party/minhook/LICENSE.txt)).
- **miniz** 3.1.2 — Copyright 2013-2014 RAD Game Tools and Valve Software; Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC, MIT ([`third_party/miniz/LICENSE`](third_party/miniz/LICENSE)).

## Build references in this repository (`bridge/refs/`, not shipped)

- **BepInEx.dll** 5.4.23.5 (compile-time build reference only; runtime deploys **BepInEx** 5.4.23.6) — BepInEx contributors, LGPL-2.1 ([`bridge/refs/LICENSE-BepInEx.txt`](bridge/refs/LICENSE-BepInEx.txt)). Source: <https://github.com/BepInEx/BepInEx/tree/v5.4.23.5>.
- **0Harmony.dll** 2.9.0 (HarmonyX) — Copyright (c) 2020 BepInEx, MIT.
- **XUnity.AutoTranslator.Plugin.Core.dll** 5.6.2 (also `il2cpp/`) — Copyright (c) 2018 Bepis, MIT.
- **Mono.Cecil.dll** 0.10.4 — Copyright (c) 2008-2015 Jb Evain, Copyright (c) 2008-2011 Novell, Inc., MIT.
- **MonoMod.Utils.dll**, **MonoMod.RuntimeDetour.dll** 22.1.29.1 — Copyright (c) 2015-2020 0x0ade, MIT.

Game-side components (BepInEx 5.4.23.6 / BepInEx 6.0.0-be.788, XUnity.AutoTranslator 5.6.2, the demosaic plugins, RuntimeUnityEditor 6.3.2) are downloaded from their official releases at first use and keep their own licences; they are not part of this package.

## MIT License

Applies to every MIT item above, each with its own copyright line:

```
Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

## Zlib License

Applies to AsmJit and AsmTK above, each with its own copyright line:

```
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

## BSD-2-Clause License

Applies to MinHook (and embedded HDE32/HDE64) above:

```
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
```
