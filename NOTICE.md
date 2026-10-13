# NOTICE

anonGameTools
Copyright 2026 the anonGameTools authors

This product includes the third-party software listed below. Full licence texts for the release package are in its `THIRD-PARTY-NOTICES/` folder.

## In the release package

- **Qt 6.12.0** — Copyright (C) The Qt Company Ltd. and other contributors, LGPL-3.0-only. Dynamically linked and unmodified; you may replace the Qt DLLs with your own build of Qt 6.12. Source: <https://download.qt.io/official_releases/qt/6.12/6.12.0/single/>. Shipped files and Qt's own third-party code: `THIRD-PARTY-NOTICES/Qt-Copyright.txt`, `Qt-LICENSE.txt`, `Qt-third-party.txt`.
- **Microsoft Visual C++ runtime** 14.x (`msvcp140*.dll`, `vcruntime140*.dll`) — Copyright (c) Microsoft Corporation; redistributed under the Visual Studio license terms.
- **Maple Mono NF CN** 7.900 — Copyright 2022 The Maple Mono Project Authors, SIL OFL-1.1 ([`fonts/OFL.txt`](fonts/OFL.txt); `THIRD-PARTY-NOTICES/Maple-Mono-OFL.txt` in the package).

## Compiled into anonGameTools and its bridge plugins

- **nlohmann/json** 3.12.0 — Copyright (c) 2013-2025 Niels Lohmann, MIT.
- **cpp-httplib** 0.27.0 — Copyright (c) 2025 Yuji Hirose, MIT.
- **SimpleJSON** — Copyright (c) 2012-2017 Markus Göbel (Bunny83), MIT.

## Build references in this repository (`bridge/refs/`, not shipped)

- **BepInEx.dll** 5.4.23.5 — BepInEx contributors, LGPL-2.1 ([`bridge/refs/LICENSE-BepInEx.txt`](bridge/refs/LICENSE-BepInEx.txt)). Source: <https://github.com/BepInEx/BepInEx/tree/v5.4.23.5>.
- **0Harmony.dll** 2.9.0 (HarmonyX) — Copyright (c) 2020 BepInEx, MIT.
- **XUnity.AutoTranslator.Plugin.Core.dll** 5.6.2 (also `il2cpp/`) — Copyright (c) 2018 Bepis, MIT.
- **Mono.Cecil.dll** 0.10.4 — Copyright (c) 2008-2015 Jb Evain, Copyright (c) 2008-2011 Novell, Inc., MIT.
- **MonoMod.Utils.dll**, **MonoMod.RuntimeDetour.dll** 22.1.29.1 — Copyright (c) 2015-2020 0x0ade, MIT.

Game-side components (BepInEx, XUnity.AutoTranslator, the demosaic plugins, RuntimeUnityEditor) are downloaded from their official releases at first use and keep their own licences; they are not part of this package.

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
