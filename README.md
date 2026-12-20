<div align="center">

<h1>anonGameTools</h1>

<p><b>多引擎单机游戏的翻译、插件与对话式修改工具</b></p>

<p><b>简体中文</b> · <a href="README.en.md">English</a></p>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/launch-zh-dark.png">
  <img src="docs/images/launch-zh-light.png" width="520" alt="启动页：选好游戏后勾选要部署的组件">
</picture>

</div>

把游戏文件（`.exe` / `.html`）拖进来，勾一勾要启用的功能，点「启动游戏」：自动识别 Unity、Web / RPG Maker、Ren'Py 与原生内存修改模式，BepInEx、大模型实时翻译、去马赛克与作弊工具就都配好了。
想开无敌、问谜题答案、改掉落率？直接跟 AnonAgent 说一声就行。

## 下载

到 [Latest Releases](https://github.com/bingjuu/anonGameTools/releases/latest) 下载，两种包内容相同，选一个就好：

| | 便携版 `anonGameTools-windows-x64-v<版本>.zip` | 安装版 `anonGameTools-Setup-<版本>.exe` |
|---|---|---|
| 怎么用 | 解压到任意可写目录，运行 `anonGameTools.exe` | 双击安装，不需要管理员，默认装到 `%LOCALAPPDATA%\Programs\anonGameTools` |
| 适合 | 想放 U 盘、想自己挑目录、不想留注册表项 | 想要开始菜单入口，在「应用和功能」里卸载 |
| 在线更新 | 下载新 zip 覆盖程序文件 | 下载新的 Setup 静默覆盖安装 |

两种都能在「设置 → 通用 → 关于」里点「检测更新」在线升级，`config.ini`、还原点和下载缓存都会保留。下载后可以用同页的 `SHA256SUMS.txt` 核对。

**运行要求**

- Windows 10（1809 及以上）或 Windows 11，x64。Qt 和 VC++ 运行库已经随包附带
- Unity 游戏（Mono / IL2CPP，含 Unity 6000.6 v108 兼容支持，32 / 64 位），以及 Web / RPG Maker MV & MZ / Twine 纯 HTML / Ren'Py / 原生内存修改（Godot、Unreal、KiriKiri、WOLF、GameMaker 等）多引擎游戏
- 翻译和对话式 Agent 需要一个大模型接口（云端服务或内置本地模型都可以）

## AnonAgent

用大白话让它查看、修改正在运行的游戏；没开游戏时，它也能帮你操作 anonGameTools 本身（选部署组件、改设置、启动游戏、看运行日志）。

| 你说 | 它会做 |
|---|---|
| 去马赛克插件漏了一块马赛克，帮我去掉 | 按材质、着色器和物体名找出场景里疑似马赛克的渲染器 → 弹出确认卡「enabled 从 true 改为 false」→ 关掉它并读回确认 |
| 这个谜题卡住了，密码是多少？ | 按关键词搜索游戏类型 → 找到谜题对象 → 直接读出答案字段（前提是游戏把答案存在内存里的对象上） |
| 史莱姆掉稀有素材的概率是多少？改成 100% | 找到掉落表、抽卡或刷怪的概率字段 → 读出当前值 → 确认后改成你要的值并读回 |
| 开无敌，再把攻击力改成 999 | 拦截受伤方法（如 `TakeDamage`）让它直接跳过 → 修改攻击力、HP 等数值，每一步都先弹确认卡 |

<table>
  <tr>
    <td width="50%"><img src="docs/images/agent-demosaic-zh.png" alt="找到漏掉的马赛克并关掉"></td>
    <td width="50%"><img src="docs/images/agent-puzzle-zh.png" alt="读出谜题密码"></td>
  </tr>
  <tr>
    <td align="center">插件漏掉的那一块，找出来关掉</td>
    <td align="center">卡关了？答案直接从游戏里读</td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/images/agent-droprate-zh.png" alt="读取并修改掉落率"></td>
    <td width="50%"><img src="docs/images/agent-cheats-zh.png" alt="无敌与攻击力 999"></td>
  </tr>
  <tr>
    <td align="center">隐藏的概率参数，看得到也改得了</td>
    <td align="center">经典作弊：无敌、改数值</td>
  </tr>
</table>

- **改之前先问你**：改游戏数值、调用游戏方法、发控制台命令、调速度、拦截方法、启动游戏、改设置、改去马赛克设置之前，都会先弹确认卡，旧值和新值写得清清楚楚。点「取消」它就不再重试。
- **改完会核对**：写入后独立读回，生效了、下次启动才生效、被拒绝了，都照实说；结果不确定时先查状态，绝不盲目重放。
- **只看真实数据**：答案来自它在游戏里实际读到的对象和数值，搜不到就说搜不到，不会编。能找到什么取决于游戏本身怎么写，同一句话在不同游戏里的效果可能不一样。
- **找不到就停下来问**：连续几轮没进展，会总结试过的办法，请你补充线索；跑得太久会停在「继续 / 停止」卡片上等你决定。
- **密钥你自己填**：需要 API 密钥时弹出密钥输入卡，由你亲手填写，Agent 自己永远拿不到密钥。
- **过程随时可看**：思考过程和每一步工具调用都折叠在对话里，点开就能看。
- **长对话不断线**：上下文窗口可选 128K / 256K / 1M / 自定义，接近上限时自动整理旧内容。

## 功能

- **多引擎原生支持**：统一 20+ 引擎指纹识别与启动器，涵盖 Unity（含 Unity 6000.6 MetadataVer 108 兼容与全原生 IL2CPP C API 运行时）、Web / Chromium CDP 桥接（RPG Maker MV/MZ、Twine/SugarCube 纯 HTML、TyranoBuilder、Electron）、Ren'Py 7/8 轻量桥接与原生 C++ 内存修改 / 硬件断点代码补丁引擎（覆盖 Godot、Unreal、KiriKiri、WOLF、GameMaker 等）。
- **四大阵营统一控制面板与全引擎变速（v1.2.0 新增）**：Unity / Web / Ren'Py / Native 四大阵营共享统一控制面板，实时开关去码与翻译；调速采用原生优先策略（兼容老版 NW.js 精简版降级），并支持按需注入 x64/x86 MinHook Speedhack。
- **MTool JSON 译文库与主机侧游戏数据库索引（v1.2.0 新增）**：支持 `ManualTransFile.json` 流式导入、0ms 翻译命中拦截、O(1) 实时录制导出与 XUAT 双向同步；主机侧自动预解析 RPG Maker MV/MZ、Ruby Marshal/RGSS、Twine、Tyrano/ASAR、WOLF 游戏数据库，AnonAgent 可直接通过 `query_game_database` 精准检索数值、物品、技能与剧情线索。
- **一键注入与低开销模式**：自动识别 Mono / IL2CPP，默认隐藏 BepInEx 控制台黑框并将 RuntimeUnityEditor 设为可选默认关闭，消除基线每帧开销；IL2CPP 首次启动自动生成注入组件并重启进游戏。
- **大模型实时翻译**：XUnity.AutoTranslator 及多引擎翻译服务接你自己的模型，支持 Chat Completions / Responses / Anthropic Messages / Gemini 四种接口和流式输出，附带术语表、游戏内词典和中文字体设置。
- **零误报多引擎去马赛克**：按模块选择，覆盖 Unity（Mono / IL2CPP / SafeRendererDemosaic）、Web / RPG Maker MV & MZ（含图片层扫描、撤销与持久化）及 Ren'Py 遮罩去码。
- **作弊工具**：RuntimeUnityEditor 加内置控制页，可以调游戏速度（Ctrl+Alt+↑ / ↓ 切档，Ctrl+Alt+0 回到 1×）、查找和读写对象、开关当前游戏的翻译。配合 AnonAgent 还能做这些经典作弊：
  - **无敌**：拦截受伤方法，让它直接跳过
  - **改 HP、攻击力 999**：找到角色对象直接改数值
  - **穿墙**：可尝试关掉角色的碰撞体，或者直接把角色传送到墙后；能不能成视游戏而定
- **备份与还原**：每次改动游戏目录前都记还原点，备份放在程序目录的 `backups/`，随时可以退回任一步，或回到「最初状态（任何改动之前）」。
- **中文路径**：游戏在中文、日文目录里时，自动映射成纯英文路径再启动，原目录不受影响。
- **已有安装**：游戏里已有兼容版本的 BepInEx / XUAT 就直接沿用，不兼容时提示，可以「一键清理」（清理前先备份）。
- 另外还有：存档位置一键打开、网络代理（系统 / 自定义 HTTP 或 SOCKS5）、亮 / 暗主题、中英界面。

<details>
<summary>还原对话框</summary>

<img src="docs/images/restore-zh.png" width="600" alt="选择还原到哪一步之前">

</details>

<details>
<summary>部署到游戏里的组件版本</summary>

这些组件不随包分发：第一次用到时从各自的官方发布地址下载，缓存在程序目录的 `vendor/`，之后不再重复下载。它们都沿用各自的许可。

| 游戏 | 组件 |
|---|---|
| Unity Mono | BepInEx 5.4.23.6（LGPL-2.1）、XUnity.AutoTranslator 5.6.2 + ResourceRedirector 2.1.0（MIT）、UniversalUnityDemosaics 1.7（GPL-3.0）、RuntimeUnityEditor 6.3.2（GPL-3.0） |
| Unity IL2CPP | BepInEx 6.0.0-be.788（LGPL-2.1）、XUnity.AutoTranslator 5.6.2 + ResourceRedirector 2.1.0（MIT）、UniversalUnityDemosaics 1.7（GPL-3.0）、Eikanya/UnityDemosaic v1.6.0（MIT）、RuntimeUnityEditor 6.3.2（GPL-3.0） |

非 Unity 游戏（RPG Maker MV/MZ、Twine/HTML、Ren'Py、Godot、Unreal、KiriKiri 等）会由引擎识别器自动匹配对应桥接或原生内存修改模式，不会向目录安装 BepInEx。

</details>

## 常见问题

**杀毒软件报毒？**
本工具会往游戏目录写 BepInEx 的 `winhttp.dll` 加载器和插件、建目录联接、下载组件，在线更新时还会运行 PowerShell 脚本，程序也没有代码签名，所以可能被误报。请只从本项目的 Releases 下载并核对 SHA256；必要时把程序目录和游戏目录加进排除项，或者自己从源码构建。

**用什么模型？本地模型行不行？**
只要是上面四种接口格式之一就行，云端服务和本地模型（比如本地跑的 Sakura）都可以。翻译和 AnonAgent 可以分别配置不同的模型。Agent 需要支持工具调用（function calling）的模型。

**第一次部署为什么要联网？**
发布包里不带任何游戏侧组件，BepInEx、XUAT、去马赛克插件等都在第一次用到时从官方地址（GitHub、builds.bepinex.dev）下载。网络不通时可以在「设置 → 通用 → 网络」里配代理。

**怎么把游戏彻底还原？**
在「启动」页点「还原」，选最底下的「最初状态（任何改动之前）」。本工具装进游戏的文件会被删掉，被改过的原文件会放回去。

**配置和密钥存在哪里？**
都在程序目录的 `config.ini` 里（安装版就是安装目录），API 密钥是明文保存的，请不要分享这个文件。翻译文本和 Agent 对话只会发给你自己配置的模型接口。

## 从源码构建

<details>
<summary>展开构建步骤</summary>

需要 Visual Studio 2022 或更新版本（MSVC x64，带 C# 编译器 csc）、Qt 6.12.1（msvc2022_64）、CMake 3.21+；IL2CPP 版插件另需 .NET SDK。版本号由仓库根目录 `VERSION`（当前 `1.5.0`）单一驱动，图标位于 `src/resources/unityTools.ico`。

```powershell
cmake -S . -B build -A x64 `
  -DQt6_DIR="<Qt>/6.12.1/msvc2022_64/lib/cmake/Qt6" `
  -DGAME_MANAGED="<某个 Mono 游戏>/<游戏名>_Data/Managed" `
  -DIL2CPP_INTEROP="<已注入过的 IL2CPP 游戏>/BepInEx/interop"
cmake --build build --config Release
```

- `GAME_MANAGED`（必填）：任一 Unity Mono 游戏的 `<游戏名>_Data/Managed` 目录，里面要有 `UnityEngine.dll` 和 `UnityEngine.CoreModule.dll`，Mono 版的游戏内插件要引用它们编译。不传或路径不对时，构建会报 `error CS0006`（找不到 `UnityEngine.dll`）。
- `IL2CPP_INTEROP`：用 BepInEx 6（be.788）启动过一次的 IL2CPP 游戏的 `BepInEx/interop` 目录，用来编译 IL2CPP 版的游戏内插件。
- `IL2CPP_CORE`（可选）：BepInEx 6 的 `core` 目录，默认取 `IL2CPP_INTEROP` 旁边的 `BepInEx/core`。

不传 IL2CPP 参数时只跳过 IL2CPP 版插件（CMake 会给出警告），主程序和 Mono 版插件照常构建；完整的发布包需要两种插件都有。

</details>

## 致谢

anonGameTools 的想法来自 [Moil's XUnity-LLMTranslateGUI](https://github.com/sorrowmoil/Moil-s-XUnity-LLMTranslateGUI)（sorrowmoil）：用一个图形界面把 XUnity.AutoTranslator 接上大模型做实时翻译，我们从它出发，一路做成了现在的样子。

部署到游戏里的组件都来自这些项目，没有它们就没有这个工具：

- [BepInEx](https://github.com/BepInEx/BepInEx)：插件加载框架（连同 [HarmonyX](https://github.com/BepInEx/HarmonyX)、[Il2CppInterop](https://github.com/BepInEx/Il2CppInterop)）
- [XUnity.AutoTranslator](https://github.com/bbepis/XUnity.AutoTranslator)（bbepis）：游戏内文本的抓取与替换
- [UniversalUnityDemosaics](https://github.com/ManlyMarco/UniversalUnityDemosaics)（ManlyMarco）、[UnityDemosaic](https://github.com/Eikanya/UnityDemosaic)（Eikanya）：去马赛克
- [RuntimeUnityEditor](https://github.com/ManlyMarco/RuntimeUnityEditor)（ManlyMarco）：游戏内调试与编辑器

程序本身用到了 [Qt](https://www.qt.io)、[cpp-httplib](https://github.com/yhirose/cpp-httplib)、[nlohmann/json](https://github.com/nlohmann/json)、[miniz](https://github.com/richgel999/miniz)、[Zydis](https://github.com/zyantific/zydis)、[AsmJit](https://github.com/asmjit/asmjit)、[MinHook](https://github.com/TsudaKageyu/minhook)、[SimpleJSON](https://github.com/Bunny83/SimpleJSON)，以及 [Maple Mono](https://github.com/subframe7536/maple-font) 字体。

## 友情链接

- [LINUX DO](https://linux.do)

## 许可

[Apache-2.0](LICENSE)。第三方组件见 [NOTICE](NOTICE.md)。
