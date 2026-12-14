<div align="center">

<h1>anonGameTools</h1>

<p><b>Translation, plugins and chat-driven tweaks for single-player games</b></p>

<p><a href="README.md">简体中文</a> · <b>English</b></p>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/launch-en-dark.png">
  <img src="docs/images/launch-en-light.png" width="520" alt="Launch tab: pick the components to deploy for the selected game">
</picture>

</div>

Drop a game file (`.exe` / `.html`) in, tick what you want, press Launch game: automatically detects Unity, Web / RPG Maker, Ren'Py, and Native Memory modes — setting up BepInEx, live LLM translation, demosaic, and cheat tools in one go.
Want god mode, a puzzle answer or better drop rates? Just ask AnonAgent.

## Download

Get it from [Latest Releases](https://github.com/bingjuu/anonGameTools/releases/latest). Both packages contain the same program; pick one:

| | Portable `anonGameTools-windows-x64-v<version>.zip` | Installer `anonGameTools-Setup-<version>.exe` |
|---|---|---|
| How | Unzip to any writable folder and run `anonGameTools.exe` | Run it; no admin rights needed, installs to `%LOCALAPPDATA%\Programs\anonGameTools` by default |
| Best for | A USB stick, a folder of your choice, no registry entries | A Start menu entry and uninstalling from Apps & features |
| In-app update | Downloads the new zip and replaces the program files | Downloads the new Setup and reinstalls silently over the old one |

Either way, Settings → General → About → Check for updates upgrades in place and keeps your `config.ini`, restore points and download cache. You can verify downloads with `SHA256SUMS.txt` on the same page.

**Requirements**

- Windows 10 (1809 or later) or Windows 11, x64. The Qt and VC++ runtimes are included
- Unity games (Mono or IL2CPP, 32 or 64 bit, including Unity 6000.6 v108 compatibility) as well as Web / RPG Maker MV & MZ / Twine HTML / Ren'Py / Native Memory (Godot, Unreal, KiriKiri, WOLF, GameMaker, etc.) games
- An LLM endpoint for translation and the conversational Agent (cloud service or built-in local model)

## AnonAgent

Ask in plain words and it looks into the running game and changes it for you. With no game running it can still drive anonGameTools itself: pick components, change settings, launch the game, read the run log.

| You say | It does |
|---|---|
| The demosaic plugin missed a mosaic, remove it for me | Lists renderers in the scene whose material, shader or object name looks like a mosaic → shows a card "enabled from true to false" → turns it off and reads it back |
| I'm stuck on this puzzle, what's the password? | Searches the game's types by keyword → finds the puzzle object → reads the answer field (as long as the game keeps the answer on an object in memory) |
| What's the slime's rare drop chance? Make it 100% | Finds the drop-table, gacha or spawn probability fields → reads the current values → after you confirm, writes the new value and reads it back |
| Turn on god mode and set my attack to 999 | Hooks the damage method (such as `TakeDamage`) so it is skipped → changes attack, HP and similar values, with a confirmation card for each step |

<table>
  <tr>
    <td width="50%"><img src="docs/images/agent-demosaic-en.png" alt="Finding and turning off a missed mosaic"></td>
    <td width="50%"><img src="docs/images/agent-puzzle-en.png" alt="Reading a puzzle password"></td>
  </tr>
  <tr>
    <td align="center">The patch the plugin missed, found and turned off</td>
    <td align="center">Stuck? The answer comes straight from the game</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/agent-droprate-en.png" alt="Reading and changing a drop rate"></td>
    <td width="50%"><img src="docs/images/agent-cheats-en.png" alt="God mode and attack 999"></td>
  </tr>
  <tr>
    <td align="center">Hidden odds: see them, change them</td>
    <td align="center">Classic cheats: god mode, stat edits</td>
  </tr>
</table>

- **Asks before it changes anything**: changing game values, calling game methods, sending console commands, changing speed, hooking methods, launching the game, changing settings and changing demosaic settings all show a confirmation card with the old and new values first. Press Cancel and it will not retry.
- **Checks its work**: after writing it reads the value back on its own and tells you plainly whether it took effect, applies on the next launch, or was rejected. When the outcome is unclear it checks the status first and never blindly replays a write.
- **Only real data**: answers come from objects and values it actually read in the game. If it finds nothing, it says so instead of making things up. What it can find depends on how each game is written, so the same request can go differently from game to game.
- **Stops and asks when stuck**: after a few rounds without progress it sums up what it tried and asks for a hint; on long runs it pauses on a Continue / Stop card for you to decide.
- **You type the keys**: when an API key is needed it shows a key input card that you fill in yourself; the Agent never gets to see the key.
- **See every step**: the reasoning and each tool call are folded into the chat; click to expand.
- **Long chats keep going**: choose a 128K / 256K / 1M / custom context window; older content is tidied up automatically near the limit.

## Features

- **Multi-engine native support**: unified 20+ engine fingerprint detector and launcher covering Unity (with Unity 6000.6 MetadataVer 108 compatibility and a native IL2CPP C API runtime), Web/Chromium CDP bridging (RPG Maker MV/MZ, Twine/SugarCube HTML, TyranoBuilder, Electron), Ren'Py 7/8 lightweight bridging, and a native C++ memory & hardware-breakpoint code-patching engine (Godot, Unreal, KiriKiri, WOLF, GameMaker, and more).
- **Unified 4-faction Control Panel & universal speed control (new in v1.2.0)**: unified live control panel across Unity, Web, Ren'Py, and Native engines with instant demosaic and translation toggles, native-first speed control (including legacy NW.js fallback), and on-demand x64/x86 MinHook Speedhack.
- **MTool JSON translation store & host-side GameDataIndex (new in v1.2.0)**: streaming `ManualTransFile.json` import, 0ms translation interception, O(1) live NDJSON recording/export, and XUAT sync; automatic host-side pre-parsing for RPG Maker MV/MZ, Ruby Marshal/RGSS, Twine, Tyrano/ASAR, and WOLF databases exposed to AnonAgent via `query_game_database`.
- **One-click inject & low-overhead FPS mode**: detects Mono / IL2CPP, hides the BepInEx console window by default, and makes RuntimeUnityEditor optional (off by default) to eliminate baseline per-frame overhead. On an IL2CPP game's first launch it generates interop assemblies and restarts automatically.
- **Live LLM translation**: XUnity.AutoTranslator and multi-engine translation server connect to your own model through Chat Completions, Responses, Anthropic Messages or Gemini, with streaming, plus a glossary, an in-game dictionary and a CJK font setting.
- **Zero-false-positive multi-engine demosaic**: module-level control across Unity (Mono / IL2CPP / SafeRendererDemosaic), Web / RPG Maker MV & MZ (with picture-layer scanning, undo, and persistence), and Ren'Py overlay demosaic.
- **Cheat tools**: RuntimeUnityEditor plus a built-in control page for game speed (Ctrl+Alt+↑ / ↓ switch presets, Ctrl+Alt+0 back to 1×), finding and editing objects, and switching translation on or off in the running game. With AnonAgent you also get the classic cheats:
  - **God mode**: hook the damage method so it is skipped
  - **Change HP, attack 999**: find the character object and change the values
  - **Walk through walls**: can be tried by turning off the character's collider or teleporting the character past the wall; whether it works depends on the game
- **Backup and restore**: a restore point is recorded before every change to the game folder, kept in the program's `backups/` folder. Go back to any step, or to "Original state (before any changes)".
- **Non-ASCII paths**: games in Chinese or Japanese folders are mapped to a plain ASCII path before launch; the original folder is left alone.
- **Existing installs**: a compatible BepInEx / XUAT already in the game is reused; an incompatible one is reported, with a one-click clean-up (backed up first).
- Also: open save folders in one click, network proxy (system / custom HTTP or SOCKS5), light and dark themes, Chinese and English UI.

<details>
<summary>Restore dialog</summary>

<img src="docs/images/restore-en.png" width="600" alt="Choose which step to restore to">

</details>

<details>
<summary>Components deployed into games</summary>

These components are not in the package: each is downloaded from its official release the first time it is needed, cached in the program's `vendor/` folder and reused afterwards. Each keeps its own licence.

| Game | Components |
|---|---|
| Unity Mono | BepInEx 5.4.23.6 (LGPL-2.1), XUnity.AutoTranslator 5.6.2 + ResourceRedirector 2.1.0 (MIT), UniversalUnityDemosaics 1.7 (GPL-3.0), RuntimeUnityEditor 6.3.2 (GPL-3.0) |
| Unity IL2CPP | BepInEx 6.0.0-be.788 (LGPL-2.1), XUnity.AutoTranslator 5.6.2 + ResourceRedirector 2.1.0 (MIT), UniversalUnityDemosaics 1.7 (GPL-3.0), Eikanya/UnityDemosaic v1.6.0 (MIT), RuntimeUnityEditor 6.3.2 (GPL-3.0) |

Non-Unity games (RPG Maker MV/MZ, Twine/HTML, Ren'Py, Godot, Unreal, KiriKiri, etc.) are automatically routed by the engine detector to their matching bridge or native memory mode without installing BepInEx.

</details>

## FAQ

**My antivirus flags it.**
The tool writes BepInEx's `winhttp.dll` loader and plugins into the game folder, creates directory junctions, downloads components and runs a PowerShell script for in-app updates, and the program is not code-signed, so some scanners may flag it. Only download from this project's Releases and check the SHA256; if needed, exclude the program and game folders, or build from source yourself.

**Which model can I use? Does a local one work?**
Anything that speaks one of the four API formats above, cloud or local (for example a local Sakura model). Translation and AnonAgent can use different models. The Agent needs a model with tool calling (function calling).

**Why does the first deployment need the internet?**
The package carries no game-side components; BepInEx, XUAT, the demosaic plugins and the rest are downloaded from their official locations (GitHub, builds.bepinex.dev) the first time they are needed. If that is blocked, set a proxy in Settings → General → Network.

**How do I fully restore a game?**
On the Launch tab press Restore and pick "Original state (before any changes)" at the bottom. Everything the tool installed is removed and changed files are put back.

**Where are my settings and keys stored?**
In `config.ini` in the program folder (the install folder for the installer version). API keys are stored in plain text, so do not share that file. Translation text and Agent chats are only sent to the model endpoints you configured.

## Build from source

<details>
<summary>Show build steps</summary>

You need Visual Studio 2022 or later (MSVC x64 with the C# compiler csc), Qt 6.12.1 (msvc2022_64) and CMake 3.21+; the IL2CPP plugins also need the .NET SDK. The release version is driven from the root `VERSION` file (currently `1.4.0`), and the application icon lives at `src/resources/unityTools.ico`.

```powershell
cmake -S . -B build -A x64 `
  -DQt6_DIR="<Qt>/6.12.1/msvc2022_64/lib/cmake/Qt6" `
  -DGAME_MANAGED="<a Mono game>/<GameName>_Data/Managed" `
  -DIL2CPP_INTEROP="<an injected IL2CPP game>/BepInEx/interop"
cmake --build build --config Release
```

- `GAME_MANAGED` (required): the `<GameName>_Data/Managed` folder of any Unity Mono game, containing `UnityEngine.dll` and `UnityEngine.CoreModule.dll`; the Mono in-game plugins are compiled against them. If it is missing or wrong, the build fails with `error CS0006` (metadata file `UnityEngine.dll` not found).
- `IL2CPP_INTEROP`: the `BepInEx/interop` folder of an IL2CPP game that has been started once with BepInEx 6 (be.788); used to compile the IL2CPP in-game plugins.
- `IL2CPP_CORE` (optional): BepInEx 6's `core` folder; defaults to the `BepInEx/core` next to `IL2CPP_INTEROP`.

Without the IL2CPP parameters only the IL2CPP plugins are skipped (CMake prints a warning); the program and the Mono plugins still build. A complete release package needs both kinds of plugins.

</details>

## Acknowledgements

anonGameTools grew out of the idea behind [Moil's XUnity-LLMTranslateGUI](https://github.com/sorrowmoil/Moil-s-XUnity-LLMTranslateGUI) by sorrowmoil: a GUI that hooks XUnity.AutoTranslator up to an LLM for live translation. We started from there and kept going.

Everything deployed into games comes from these projects; this tool would not exist without them:

- [BepInEx](https://github.com/BepInEx/BepInEx): the plugin framework (with [HarmonyX](https://github.com/BepInEx/HarmonyX) and [Il2CppInterop](https://github.com/BepInEx/Il2CppInterop))
- [XUnity.AutoTranslator](https://github.com/bbepis/XUnity.AutoTranslator) (bbepis): capturing and replacing in-game text
- [UniversalUnityDemosaics](https://github.com/ManlyMarco/UniversalUnityDemosaics) (ManlyMarco) and [UnityDemosaic](https://github.com/Eikanya/UnityDemosaic) (Eikanya): demosaic
- [RuntimeUnityEditor](https://github.com/ManlyMarco/RuntimeUnityEditor) (ManlyMarco): in-game debugging and editor

The program itself uses [Qt](https://www.qt.io), [cpp-httplib](https://github.com/yhirose/cpp-httplib), [nlohmann/json](https://github.com/nlohmann/json), [miniz](https://github.com/richgel999/miniz), [Zydis](https://github.com/zyantific/zydis), [AsmJit](https://github.com/asmjit/asmjit), [MinHook](https://github.com/TsudaKageyu/minhook), [SimpleJSON](https://github.com/Bunny83/SimpleJSON) and the [Maple Mono](https://github.com/subframe7536/maple-font) font.

## Community

- [LINUX DO](https://linux.do)

## License

[Apache-2.0](LICENSE). Third-party notices: [NOTICE](NOTICE.md).
