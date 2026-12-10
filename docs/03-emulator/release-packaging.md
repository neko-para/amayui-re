# `emulator-lift-aot` 可分发产物 —— 设计（2026-12-02）

> ⚠ **2026-12-05 结构 / 命名变更**：产品名已改为 GUI `amayui` / CLI `amayui-cli` / 共享 DLL `amayui-core`；
> 目录与 target 归属见 `repo:docs/03-emulator/architecture.md` §3/§4。本文正文里的 `emulator-lift-aot` / `AGE-CN` /
> `AmayuiCN.app` / `libemulator-lift-aot-core` / `src/runtime` / `aot_main.cpp` 是 **2026-12-02 的历史读数**，
> 路径按 architecture.md 的映射读；⛔ 不要按本文的旧路径直接构建。

> ★ 本文件是**设计**：口径已定，待裁决项集中在 §7（要用户点头的才列在那里）。
> 关联需求单 `REQ-01M8S8DVJKQJ788FXRYWHKJY2S`（发行产物总单）。实现完成后本文件仍是真源；⛔ 不要把它改成进度表。
> 口径：win32 = **zip 解压即用**（无 msi/安装器）· macOS = **非沙盒 `.app`**（**按宿主架构原生编译**，无 Rosetta）
> · 包**不自包含游戏资源**（游戏安装目录仍由玩家提供）· win exe 嵌 RC 图标（另有 agent 实现）。
> 本文所有"现在怎么满足"都带 `文件:符号` 或命令读数；⛔ 没有一处写"大概需要"。
> 读法：**§1 是全部结论的地基**，§2/§3 是两个形状，§4/§5 是两条必须先修的能力，§6 是工具落点。

---

## 1. 运行时隐式依赖清单

| # | 依赖 | 现在怎么满足 | 换机 / 换目录会怎样 | 分发时谁提供 |
|---|---|---|---|---|
| 1 | **游戏安装根** | `--game-dir` → `AMAYUI_GAME_DIR` → `AMAYUI_INSTALL` → 硬编码探测 `E:\Games\Eushully\天結`（`aot_main.cpp:1176-1182`）。⚠ **没有 `--install` 这个 CLI**：那是 `AMAYUI_INSTALL` 环境变量与 `tools/release.mjs --install`（两回事） | 玩家机上探测必失败 ⇒ `game_dir` 空 ⇒ VFS 无根 ⇒ **第一次文件调用就 `shimAbort`**（`kernel32_file.cpp:747-748`），不是 exit 2 | 配置文件（§4）/ 首次设置界面；**包内不放游戏** |
| 2 | **执行源 PE（pin）** | 构建期把 `AGE.EXE__dumped.sectfix.EXE`（1,746,944 B）的 sha 写进 `out/aot/lift_pin.h`：`1937f086…`、entry `0x004EDBDE`（`lift_pin.h:10-11`）；启动核对，不符 **exit 2**（`aot_main.cpp:1218-1226`） | 没有第二份能过 pin ⇒ 玩家拿不到能跑的 exe（零售 `AGE.EXE` 是加壳件，pin 必不符） | **必须随包**这 1.7 MB（版权未决，见 §7-1）；首启解壳是另一条单子 |
| 3 | **cwd** | 只影响 `--exe` 缺省候选 `corpus/assets/age/…`（`aot_main.cpp:216-219`）与相对路径入参；其余解析一律绝对化 | **解压目录双击**：cwd = 解压目录 ⇒ 候选不命中 ⇒ 同 #2 的 exit 2；**Finder 双击**：cwd 是 `/` 或 home ⇒ 必失败 | 配置里给绝对/相对 exe 的路径，⛔ 不查 cwd（`aot_main.cpp:76-84` 已是这条口径） |
| 4 | **appdata / 存档** | **发行版必填，见 §4**（2026-12-02 裁决：⛔ 不支持 `install`）。给 `--appdata` ⇒ 伪造前缀 `<appdata>/{Roaming,Local,Documents}`（`vfs.h:115-121`）+ 写影子 `<appdata>/Game`（`vfs.h:141-148`）+ **每次启动清空 `<appdata>/Local/Temp`**（`vfs.cpp:887`）；存档落 `<appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`。缺省根 = **`<distRoot>/AppData`**（二进制旁边） | 换机：存档跟着 appdata 目录走，**不与真机存档互通**（要互通只能用未实现的 `system`） | GUI target 自己解析（缺/无效 ⇒ `<distRoot>/AppData`，建不了 ⇒ exit 2）；⛔ 不回退到 `install` |
| 5 | **配置文件** | **现在不存在**任何通用配置；唯一的落盘配置是插件用 `<--appdata>/plugin-config.json`（`aot_main.cpp:1284`） | 无配置 ⇒ 玩家只能靠 cmd 传参（zip 里没有解释器） | 新建（§4） |
| 6 | **注册表 / 引擎设置落盘** | 注册表整体 **no-op、不落盘**（`RegQueryValueExA` 恒 `FILE_NOT_FOUND`、`RegSetValueExA` 只回成功，`advapi32_registry.cpp:1-21`）；但引擎**还有一条文件回退**：AppData 拿不到时按 `set:RegFilePath` 往安装树写 `SYS4REG.INI`（`dynamic_exports.cpp:36-38`） | 不构成换机风险，但**设置存在哪完全取决于 appdata 档**（§4）：注册表那条永远丢，文件那条跟着所选目录走 | 不提供（跟随 §4 的 appdata 档） |
| 7 | **环境变量** | 读取点：`LIFT_AGE_EXE`/`AMAYUI_AGE_EXE`（`aot_main.cpp:210`）、`AMAYUI_GAME_DIR`/`AMAYUI_INSTALL`（`:1177-1178`）、`WINDIR`/`SystemRoot`（`:264-265`）、`LIFT_FAULT_DUMP`（`memory.cpp:283`） | 玩家机上这些都不设 = 全空，不报错（只有 #1 的连锁反应） | ⛔ 不把 env 当玩家配置面；保留为覆盖（优先级见 §4） |
| 8 | **宿主字体（正文/UI 字形）** | **编译期绝对路径** `LIFT_HOST_FONT_PATH` = `<repo>/corpus/assets/fonts/Amayui-CN_cnjp.ttf`（`CMakeLists.txt:984-986`），粗体由同规则派生（`font.cpp:76-90`）。★ **没有** 任何运行期覆盖主 face 的开关：`--std-font` 只写 `cfg.std_path`（`aot_main.cpp:1059-1071`） | 玩家机没这个路径 ⇒ 每个字形/度量/`TextOut` 都失败，只打**一条** stderr warn（`font.cpp:788-794`）⇒ **游戏能跑但一个字都看不见** | ⛔ 必须随包（两份 45.9 MiB）+ **改代码**成 exe 相对路径（本节第一号必修） |
| 9 | **AGERC.DLL** | 启动时 `vfs.resolve("AGERC.DLL")` 后真实装载（`aot_main.cpp:1418-1438`）；缺 ⇒ 只 warn，后果是 `LoadLibrary` 0+126 ⇒ 引擎弹错误框 | 玩家原版 AGERC = 日文主菜单；**换成我们的 AGERC（FileVersion 39.1.0.0，实测读 `corpus/assets/agerc/AGERC.DLL`）会与玩家 `SYS4INI.BIN` 的 `RCVERSION` 比对**，不等则「AGERC.DLLのバージョンが異なります」并退出（`kernel32_version.cpp:11-24`） | v1 **不 bundle**（见 §5）；玩家自备 |
| 10 | **`SYS4INI.BIN`** | 玩家安装根下的 446,558 B（`links/install`），引擎启动读 `RCVERSION` 与字体索引；⚠ 内容**是压缩/加密的**（ASCII 与 UTF-16 都搜不到 `RCVERSION`，本机实测）⇒ 我们**没有**运行时读它的手段 | 缺 ⇒ 版本检查与字体索引链断（#9 的版本比对也失去左值） | 玩家提供（属游戏本体） |
| 11 | **翻译叠加层** | 运行时**完全不认识** `patch.json`/`translations`（`rg -n 'patch\.json|translations' apps/emulator-lift/src` **0 命中**）；汉化只是 BIN/AGF **裸文件放安装根**，引擎"先试外围文件、失败再从 ALF 取"（`kernel32_file.cpp:1075`） | 包内若把 BIN/AGF 放进自己的目录而不接进 VFS ⇒ 一个字都不生效（当前 VFS 没有读侧 bundle 层） | 随包（§5） |
| 12 | **DLL 依赖** | exe 直连 4 个：`SDL3.dll`、`Zydis.dll`、`freetype.dll`、`libpng16.dll`（exe 字节里含这些导入名；链接行 `out/build.ninja:1875`）；freetype **再带 4 个**：`z.dll` `bz2.dll` `brotlicommon.dll` `brotlidec.dll`（读 `out/freetype.dll` 导入名）。CRT：`VCRUNTIME140.dll` / `MSVCP140.dll` / `api-ms-win-crt*`（exe 字节里可见）；`d3dcompiler_47.dll` 由系统提供 | 只拷 exe ⇒ 启动即 126；换机缺 VC 运行库 ⇒ 同样 126 | **8 个 DLL 随包**（≈4.1 MiB，放在 exe 同目录）；VC 运行库见 §7-3 |
| 13 | **音频后端** | 缺省 `--audio off`（`aot_main.cpp:308`），`--sound` 缺省关（`:315`） | 玩家双击 = **全程无声**，且无任何提示 | 配置里给 `audio: "sdl"` + `sound: true` |
| 14 | **视频（DShow）** | 字节只来自 guest 的源 pin（`runtime/dshow/graph.cpp:366`），不依赖系统 codec | 无影响 | 不提供 |
| 15 | **呈现后端** | 缺省 `--present headless`（`aot_main.cpp:340`）⇒ 只建**隐藏**窗口；无 GPU 直接拒绝启动（`aot_main.cpp:1080-1105` 段注） | 双击 = 进程活着但**没有窗口**（headless 缺省）；旧显卡/虚拟机缺 D3D11 ⇒ 硬失败 | 配置里给 `present: "window"` |
| 16 | **日志 / 崩溃报告** | 全部走 **stderr**，**没有文件日志**（`rg -n -- '--log-file|freopen' apps/emulator-lift/src` **0 命中**）；`.ips` 只在 `--user-run` 或 `LIFT_HOST_FAULT_CRASH` 且**仅 POSIX**（`memory.h:197-204`） | 双击/Finder 启动时 stderr 无人接收 ⇒ 所有诊断不可见；win 上 `shimAbort` = 中止，玩家只看到"闪退" | 必修：可见错误面（§4 的设置对话框 + 可选 `--log-file`） |
| 17 | **可选：宿主侧脚本** | `--plugin hud` 解析 `<exeDir>/scripts/ui/hud.js`（`plugin_search.cpp:172-174`）；`scripts/ui/{hud,kit,settings-page}.js` 共 58 KB | 包内不带 ⇒ `--plugin hud` exit 2（不影响主流程） | v1 不带（HUD 是调试面） |

**两种启动情形的现状（结论：现在两种都不可用）**

| 情形 | argv[0] | 会怎样 |
|---|---|---|
| win：解压目录里双击 exe | 绝对路径、含分隔符 ⇒ `exeDirOf` 有值（`aot_main.cpp:60-65`） | #1 探不到游戏 ⇒ `shimAbort`（**abort，不是 exit 2**，无任何可见消息）；就算配好了，#15 也让它**没有窗口**、#13 无声 |
| mac：Finder 双击 `.app` | `CFBundleExecutable` 的绝对路径 ⇒ `exeDirOf` 有值 | 同上，且 stderr 进 unified log（玩家不会去看）；`.app` 的"点开就退"没有任何提示 |

---

## 2. win zip 草案

```
AmayuiCN-v<X.Y>-win64/
  AGE-CN.exe                     ← 从 CMake install tree `out/gui-stage/AGE-CN.exe` 读（构建期 `OUTPUT_NAME AGE-CN`）；CLI target 不进包
  SDL3.dll Zydis.dll freetype.dll libpng16.dll z.dll bz2.dll brotlicommon.dll brotlidec.dll
  amayui.json                    ← 便携配置（§4），带注释字段 = 空模板
  fonts/Amayui-CN_cnjp.ttf  fonts/Amayui-CN_cnjp-Bold.ttf
  resources/age/AGE.EXE          ← **执行源 PE**（pin 的那一份，1,746,944 B）
  resources/*.BIN                ← 汉化脚本（= patch.json 的 keys，release.mjs 已能产出）
  resources/*.AGF                ← 汉化 UI（= corpus/assets/ui-agf/*.AGF）
  resources/manifest.json        ← 清单：每条 {rel, sha256, size, 来源}（§5 的缺件判据）
  resources/plugins/index.json   ← 随包插件清单（默认启用；**唯一**枚举面）
  resources/plugins/<id>.ts      ← 插件入口 + settings.ts + lib/**（保持相对布局）
  plugins/                       ← **用户**脚本目录（玩家自放；默认禁用；⛔ 不随包）
  安装说明.md  CHANGELOG.md
```

★ **BIN / AGF 摊平在 `resources/` 根**（2026-12-03 父级裁决，P0-2）：运行期 `bundle_dir = resources`
（`aot_app.cpp`），VFS bundle 层把 **guest 根**逐段映射到 bundle 根（`vfs.cpp`），引擎请求的是
`$1$SCINIT.BIN` / `MI040.AGF` 这类**根名**。⇒ 包内必须是 `resources/<name>.BIN|AGF`；
放进 `resources/BIN/`、`resources/AGF/` 会让启动清单校验全绿、运行期读不到包内件而回落安装树 / ALF
的日文原件（静默不生效）。`resources/age/AGE.EXE` 与 `resources/manifest.json` 保留子路径。

★ **随包插件**（2026-12-03 父级裁决）：发行包**正常携带插件**。真源 = 仓库 `release/plugins.json`
（allowlist，`entry` 相对 `apps/emulator-lift/`）；打包器把入口、共享 `settings.ts`、整个 `lib/**`
复制成 `resources/plugins/**`，并生成 `resources/plugins/index.json`
（`{schema:1,plugins:[{id,name?,entry,sha256}]}`；`sha256` = **入口字节**，模块图完整性仍由
`resources/manifest.json` 逐文件覆盖）。插件文件全部作为 products 进 manifest。
- ⛔ **随包插件不扫目录**：`resources/plugins/` 里未列入 index 的文件不会被装载；清单是唯一枚举面。
- **用户脚本**放 `<distRoot>/plugins/*.ts|js|mts`（非递归）：默认禁用，只有 `amayui.json` 的
  `plugins.user_enabled` 命中才装载；未启用时⛔ 不执行顶层代码。该目录不存在是正常。
- 启停状态只在 `amayui.json` 的 `plugins.disabled` / `plugins.user_enabled`；只影响 **GUI target**
  的自动装载，CLI target 仍只认显式 `--plugin`。
- allowlist 缺件 / 坏 id / `entry` 越界 ⇒ `problems` + exit 1，**一个文件都不落**。

* **玩家提供**：只有游戏安装目录（ALF / `SYS4INI.BIN` / 原版 `AGERC.DLL` / `AGE-EXTEND.TTF`）。⛔ 包里不复制游戏。
* **必须随包**：#2 执行源 PE · #8 两份字体 · #12 八个 DLL · #11 翻译件。**不随包**：`*.pdb`（41 MB）、`*.map`（12 MB）、`*.lib`/`*.obj`/`*.ll`、`vcpkg_installed/`、`config.json` 以外的一切生成物。
* **DLL 放同目录**（Windows 先搜 exe 目录）⇒ 不写注册表、不改 PATH，符合"解压即用"。
* **README / 安装说明**放根目录（同现有 `release/安装说明.md` 的位置语义）；`安装说明.md` 的步骤从"复制 BIN/AGF/AGERC 到游戏目录 + 装字体 + LE 启动"改成"解压 → 双击 `AGE-CN.exe` → 选游戏目录"，**不再需要 LE、不再需要装字体、不再需要改字体的游戏内设置**（字形一律来自宿主 Amayui CN，名字只是标签 —— `gdi32_font.cpp:392-393`）。
* **RC 里还该有什么**（另一 agent 实现，这里只定内容）：① `RT_GROUP_ICON` 多尺寸 **16/24/32/48/64/128/256**（单一源图派生）；② `VERSIONINFO`：`FileVersion`/`ProductVersion` **取自 `release/CHANGELOG.md` 的版本节**（与 zip 名同一真源）、`CompanyName`/`ProductName`/`OriginalFilename`/`LegalCopyright`；③ `manifest`：只写 `asInvoker` + `longPathAware`。⛔ 不写 `dpiAware`（SDL3 运行期自己设，两处各说一套必漂；本仓 `rg -i dpi` 在 `src/` 的命中全是 `readPin` 误匹配）；⛔ 不加 `activeCodePage=UTF-8`（未验证，CRT 窄接口会换码页）。
* ★ 图标是**玩家唯一看到的图标**：本仓无 `SDL_SetWindowIcon`（`rg` 0 命中）⇒ 任务栏用的是 exe 的 RC 图标。

---

## 3. mac `.app` 草案

★ **分发形态也是 zip，玩家看到的仍然是一个目录**（用户 2026-12-02 口径）：`.app` 只装**入口与它自己的
运行件**（`AGE-CN` + core dylib + `Info.plist` / 图标 / 签名），资源（`fonts/` `resources/` `amayui.json`）
放在 **`.app` 旁边的分发根**，与 win 完全同构。mac 由 CMake 的 `MACOSX_BUNDLE` 构建
`AGE-CN.app`（CMake 放 `Contents/MacOS/AGE-CN`、`Info.plist`、`Resources/AppIcon.icns`）；
install 阶段把 bundle 目录改名为 `AmayuiCN.app`、装 core dylib；ad-hoc 签名由 package 对最终 `.app` 做一次。
package 只读取 CMake install tree、整棵复制 `.app`、对最终 bundle 做一次 ad-hoc 签名再打 zip，不重写 bundle 内任何文件。

```
AmayuiCN-v<X.Y>-macos-arm64/            ← 分发根（zip 解开后就是这个目录）
  AmayuiCN.app/Contents/                ← 整棵复制自 CMake install tree
    Info.plist
    MacOS/AGE-CN                        ← **GUI target**（按宿主架构原生编译：Apple Silicon = arm64）
    MacOS/libemulator-lift-aot-core.dylib ← 入口的 `@rpath` 依赖，随 `.app` 进包
    Resources/AppIcon.icns              ← 唯一放在 Resources 的东西（图标）
  amayui.json                           ← 与 win 同名同格式（可写；**不在 bundle 内** ⇒ 不碰封条）
  fonts/…  resources/…                  ← 与 win 逐项同构
  安装说明.md  CHANGELOG.md
```

★ **资源根（两平台统一）**：`distRoot()` = mac 且 `exeDir` 在 `*.app/Contents/MacOS` 下 ⇒ 取 **`.app` 的父目录**；否则 `= exeDir`。
⛔ 不把资源放进 `Contents/Resources/`（Apple 惯例），因为那会让两平台的目录结构分叉、且必须新加 `--bundle-root` 一类开关。
⚠ 玩家把 `.app` 单独拖进 `/Applications`（丢了兄弟目录）⇒ 必须**响亮报错**（"包不完整：缺 fonts/ 或 resources/，请保留整个目录"），⛔ 不许静默用空资源跑。
★ 附带收益：配置写在 bundle 外面 ⇒ **不破坏 ad-hoc 封条**（`codesign --verify --deep --strict` 不受玩家改配置影响）。

* **架构**：`macos-arm64` preset = `VCPKG_TARGET_TRIPLET=arm64-osx`（`CMakePresets.json`），并用**同名 overlay triplet** `apps/emulator-lift/triplets/arm64-osx.cmake` 设 `VCPKG_OSX_DEPLOYMENT_TARGET=12.0`（stock triplet 不设 ⇒ 依赖会是宿主默认 minos）。IR 与宿主架构无关、上一轮已在 arm64 原生跑过（shape `split8-O2-lto-abi`）⇒ **不做 Rosetta**，`Info.plist` 不写 `LSArchitecturePriority`。
  **universal 结论：不做**。代价 = 两个 triplet（`arm64-osx` + 无现成 preset 的 `x64-osx`）× 两棵树构建 × 每个二进制与**每个 dylib** 都要 `lipo` 后才能签一次；而收益只覆盖 Intel Mac。要支持就**另发一个 x64 `.app`**（同一条流水线，只换 triplet），代价线性且可控。
* **Info.plist 必需键**：`CFBundleIdentifier`（`dev.amayui.cn.emulator`）· `CFBundleName`=`AmayuiCN` · `CFBundleExecutable`=`AGE-CN` · `CFBundlePackageType`=`APPL` · **`CFBundleIconFile`=`AppIcon`**（不带扩展）· `CFBundleShortVersionString`=（dev 固定 `0.0.0`；release 显式给 `-DLIFT_BUNDLE_SHORT_VERSION=X.Y`）· `CFBundleVersion`=（由它派生的纯数字）· **`LSMinimumSystemVersion`=`12.0`**（arm64 本身要 11+，12 是保守下限）· **`NSHighResolutionCapable`=true** · **`NSSupportsAutomaticGraphicsSwitching`=true**。
* **非沙盒**：无 entitlements、无 `com.apple.security.app-sandbox`。入口有一条 **app 内** dylib 依赖
  `@rpath/libemulator-lift-aot-core.dylib`（CMake install 产在 `Contents/MacOS/` 同目录，随 `.app` 进 zip）。
  package 的探针只允许这一条非 `/usr/lib` / `/System/Library` 依赖；**其它**非系统 dylib 仍当场报错
  （本链不维护通用 dylib 闭包）。
* **签名 = package 对最终 `.app` 做一次 ad-hoc、不公证**：package 整棵复制 CMake install tree 的
  `AmayuiCN.app` 后执行 `codesign --force --deep --sign - AmayuiCN.app`（`--deep` 覆盖 `Contents/MacOS/`
  的 core dylib），然后打 zip；**不在 Ninja 构建/install 阶段签名**。可用
  `codesign --verify --deep --strict` 只读复核，`codesign -dv --verbose=2` 只应看到 `Signature=adhoc`。
  ⛔ 不重写 bundle 内任何文件（Info.plist / 图标 / core dylib 全来自 install tree）。
* **Gatekeeper**：未公证 ⇒ 首次启动被拦。安装说明写：① `xattr -dr com.apple.quarantine /Applications/AmayuiCN.app`（从 zip 解出来的必然带隔离标记）；② 若仍被拦：**系统设置 → 隐私与安全性 → "仍要打开"**（macOS 15 起 Apple 移除了 ⌃点按→"打开"的绕过，老系统仍可用）。提示原文是「"AmayuiCN" 无法打开，因为 Apple 无法检查其是否包含恶意软件」——说明里**逐字**给出这句，让玩家认得出。
* **`.icns` 怎么来**：源图 = 仓库里的 `apps/emulator-lift/assets/win/amayui.ico`（与 RC 同一张）。实测该 `.ico` 的 15 个条目**全是 DIB/BMP、没有 PNG 载荷**，最大只有 256×256 ⇒ 不能"读 PNG 块"。生成逻辑在纯 node 的 `tools/lib/icns.mjs`：解 256 的 DIB（BGRA、自下而上）→ 编码 PNG → 下采样 128/64/32 → 写 `ic08`256 / `ic13`256 / `ic07`128 / `ic12`64 / `ic11`32；**只写有真源的尺寸，不放大到 512/1024**。`AppIcon.icns` 由 **CMake install** 产出到 `.app` 里（`tools/make-icns.mjs` 可单独复核），package 只整棵复制、⛔ 不再生成。
* **资源目录同构**：资源根见上面的 `distRoot()` 规则（win = exe 目录；mac = `.app` 的父目录）。⇒ 两平台的 `fonts/` `resources/` `amayui.json` **逐项同构**，`exeDirOf(argv[0])`（`aot_main.cpp:60-65`）仍是 win 的直接来源；mac 只多一步"从 `Contents/MacOS` 上溯三层"。⛔ 不把数据塞进 `Contents/Resources/`（会让两平台分叉）。

---

## 4. 便携配置 + 设置界面（新增能力，必做）

> ★ **2026-12-04 现行口径**：启动配置界面已改为**一个 SDL 窗口 +「启动」「设置」两个 tab**
> （Dear ImGui，`src/ui/config_window.*`）；插件在设置页是复选框列表，不再逐项弹 message box。
> 本节下面的“三段式 / 原生对话框 / 逐项问答”是**历史选型快照**，只保留决策依据；现行行为以
> [`plugin-management.md`](plugin-management.md) §5 为准。

**位置**：`<distRoot>/amayui.json`（win = exe 目录；mac = `.app` 的父目录，见 §3 的 `distRoot()`）—— **两平台同一个相对位置**，
且**在 bundle 外面** ⇒ 不碰 `.app` 封条、不需要 `~/Library/Application Support` 的副本（分发形态本来就是"一个目录"，用户 2026-12-02 口径）。
★ **两个 target**（用户 2026-12-02 裁决，见 `entry-binary.md` §⑥）：`emulator-lift-aot`（CLI，开发 / CTest）**永不读配置、永不弹窗**；
新 **GUI target** 才是发行入口，配置与界面只在它里面。⇒ 不再需要"发行标记门"，`out/` 里放什么都影响不到测试。
（可选的防误用：GUI 侧认 `<exeDir>/resources/manifest.json` 在场，缺了报"包不完整"。）写不进去（只读介质）⇒ 明确报错，不静默降级。
★ CLI 侧另有 **`--cli-config [path]`**：预设的是 **CLI 启动参数**（`{"schema":1,"args":[…]}`），⛔ 与本节这个 `amayui.json` 无关、也不影响 GUI；用法见 `apps/emulator-lift/README.md` §4.6。

**格式**：严格 JSON（**JSON 不支持注释**；模板里用 `"_readme": [...]` 写说明，载入器忽略一切 `_` 前缀键）。
`nlohmann-json` 已在依赖里（header-only；`plugin_config.cpp` / `plugin_patch_index.cpp` / `control_ws.cpp` 已在用），
但 `aot_main.cpp` 今天**没有** include 它 ⇒ 新 TU 自己 include（"零新依赖"的依据是这一条）。

| 键 | 缺省 | 说明 |
|---|---|---|
| `schema` | `1` | 未知 schema ⇒ 硬错 |
| `game_dir` | 空 | 玩家游戏根。**相对路径按 exe 目录解析**，⛔ 不按 cwd |
| `exe` | `resources/age/AGE.EXE` | 执行源（pin 的那份） |
| `bundle_dir` | `resources` | 汉化资源叠加目录（§5） |
| `appdata` | **必填**（见 §4；缺/无效 ⇒ 用 `<distRoot>/AppData`） | `{"mode":"system"}`（待实现）或 `{"mode":"custom","path":"…"}`；⛔ 发行版**不支持 `install` 档**（不给 AppData） |
| `present` | `"window"` | 覆盖 `--present` 的缺省 headless |
| `audio` | `{"mode":"sdl","sound":true}` | 覆盖缺省的 off / 静音 |
| `font` | `{"face":"fonts/Amayui-CN_cnjp.ttf"}` | **主 face**（补 #8 的缺口） |
| `plugins` | 空（全启用 / 全禁用） | `{"disabled":[…],"user_enabled":[…]}`；两个字符串数组，元素形状 `^[A-Za-z0-9._-]{1,64}$`。`disabled` = 随包插件稀疏禁用（缺省全启用），`user_enabled` = 用户脚本显式启用（缺省全禁用）；只影响 GUI 自动装载 |

**`appdata` 两档（2026-12-02 裁决：发行版**必填**，⛔ 不支持 `install`）** —— `install`（不给 AppData、引擎自己回退写安装树）只留在 CLI/测试路径，**不进发行版**：

| 档 | 语义 | 现在有吗 | 代价 / 风险 |
|---|---|---|---|
| `system`（**真机常态**） | `CSIDL_LOCALAPPDATA/APPDATA/PERSONAL` 直接映射到宿主真实 `%LOCALAPPDATA%` / `%APPDATA%` / `%USERPROFILE%\Documents`（`shell32.cpp:20-38`）；存档与真机**互通** | ❌ **必须新写**：唯一入口 `setAppDataDir` 只走"伪造根 + 影子"（`vfs.h:178-190`） | 要加一条"真实系统目录"映射分支，并**跳过** `vfs.cpp:887`（否则删真实 `%LOCALAPPDATA%\Temp`）；win 上共用玩家 AppData（写坏 = 真坏）；mac 没有 Windows AppData ⇒ 用 `SDL_GetPrefPath`（`~/Library/Application Support/…`） |
| ~~`install`~~（**发行版不支持**） | 不给 `--appdata`：`SHGetFolderPathA` 返 `E_ACCESSDENIED` ⇒ 引擎自己回退、直接写**安装树**。⚠ 这**不是**"把 appdata 指到安装目录" | 只在 CLI / CTest 路径 | 存档落玩家游戏目录（只读介质直接失败）；插件 `ctx.appdata`/`ctx.config`、VFS 缓存/目录索引全不可用 ⇒ **发行版禁止** |
| `custom`（**缺省档**） | `--appdata <dir>`：把 `<dir>` 当成**一个伪造的 AppData 根**（`Roaming`/`Local`/`Documents` 前缀 + 写影子 `<dir>/Game` + **每次启动清 `<dir>/Local/Temp`**）⇒ 存档落 `<dir>/Local/Eushully/…`、安装树保持只读。★ **缺省 = `<distRoot>/AppData`**（二进制旁边；缺目录就建，建不了 ⇒ exit 2） | ✅ 现状 | 与真机存档**不互通**。⚠ 把 `<dir>` 指成游戏目录 ≠ `install`（会同时得到 AppData 视图 + `<gameDir>/Game` 影子，插件层还拒绝） |

★ **"想共享真机存档"只有 `system` 一档能做到**：真机存档在 `%LOCALAPPDATA%\Eushully\天結いキャッスルマイスター\SAVE\`（`saves/README.md`）。
⚠ **⛔ 不要用 `custom` 指向 `%USERPROFILE%\AppData` 来假装互通**：那会让每次启动 `remove_all(<appdata>/Local/Temp)`（`vfs.cpp:887`，无条件）删掉**真实**的用户 Temp。

**与 CLI 的优先级**：`--flag`（最高）> 环境变量 > `amayui.json` > 内置缺省。环境变量只有 `AMAYUI_GAME_DIR` / `AMAYUI_INSTALL`
（`aot_main.cpp:1177-1178`）与 `LIFT_AGE_EXE` / `AMAYUI_AGE_EXE`（`:210`）两组，**其余键没有 env 层**。
实现必须先解析 CLI（给 `present` / `audio` / `sound` / `exe` / `game_dir` / `appdata` 各加一个 `_set` 标志）再分层，
⛔ 不许用"变量是不是空"当"给没给"（那会让 config 把 env 压下去，直接违反本行优先级）。
⚠ 现存的硬编码探测 `E:\Games\Eushully\天結`（`aot_main.cpp:1180-1182`）**必须移出发行版**（改成 dev 构建的编译期开关）。

**界面触发**：**GUI target 启动时总是弹配置界面**（用户 2026-12-02 口径）—— 这同时解决了"发行包带空模板 ⇒ 界面永远死代码"那个坑，
也给玩家一个**事后改设置**的入口。⛔ 不要按"配置文件是否存在"判触发条件。
非交互环境（CI / 脚本 / 无桌面）：`--no-ui` + `SDL_Init(VIDEO)` 失败或 `SDL_VIDEODRIVER=dummy` ⇒ 不弹、一行指路、
缺关键键就 exit 2。⛔ 不用 `isatty` 判定（mac Finder 无 tty、win 双击是控制台 exe，两个方向都会判错）。

**两个 CLI 入口**（GUI target 上；必须进 `--help`）：`--no-ui`（不弹界面，供 CI / 脚本）· `--config <path>`（显式给一份配置，仍是 CLI 之下的缺省来源）。
`--no-config` 降级为**可选诊断**（CLI target 本来就不读配置）。

**启动摘要 → 设置 → 插件管理（C2，2026-12-03）** —— GUI target 的原生对话框流程：

- 每次启动先弹**摘要框**：`[开始游戏]` `[设置…]` `[退出]`；正文含游戏目录 / AppData / 插件计数（随包 N 项 · 用户 K 项，各含启用数）。
- `设置…` 进二级菜单：`[修改游戏目录]` `[插件管理]` `[返回]`。
- **插件管理**是逐项串行问答（不建自绘窗口）：每项显示 `插件 k/N` / id / 名称 / **来源**（随包 · 用户）/
  **状态**（启用 · 禁用）/ 相对 distRoot 的路径；按钮 `[启用/禁用]` `[下一条]` `[返回]`。
  - **随包** = `resources/plugins/index.json` 清单（默认启用）；**用户** = `<distRoot>/plugins/*.ts|js|mts`
    （默认禁用；未启用时⛔ 不执行顶层代码）。用户项正文注明"启用后本次启动即装载（会执行顶层代码）"。
  - 切换**立即原子写** `amayui.json` 的 `plugins.disabled` / `plugins.user_enabled`；写成功后
    **本次启动即生效**（preflight 之后按新状态拼装载路径）。只读介质写失败 ⇒ 错误框 + 保持旧状态 + 继续，⛔ 不 exit。
  - 设置项本身仍在**游戏内 HUD 设置页**；启动界面只管启停，本轮不做逐项设置表单。
  - 命令行 `--plugin` 指定的插件**总是装载**，不受这里的开关影响。
- `--no-ui`：不弹、不写；配置里的启停状态仍照旧参与本次自动装载（GUI target）。

**坏配置怎么报**：能解析但值不合法（`game_dir` 不存在 / 不是目录 / 目录里没有 `AGE.EXE` / `appdata.mode` 未知）⇒ **exit 2 + 明确指出"哪个文件、哪个键、期望什么"**，⛔ 不回落、⛔ 不换别的目录试。`schema`/JSON 语法错同档。

**设置界面（两种最小形态的评估与结论）**

| 形态 | 代价 | 问题 |
|---|---|---|
| ① 独立 `amayui-settings`（win 小 exe / mac 小 .app） | win：原生 Win32 对话框（`DialogBoxIndirect` + 自制模板，约 200–300 行）；mac：AppKit `.mm`（`NSOpenPanel`+`NSAlert`，约 80 行）**或**同样用 SDL | 多一个 target、多一个图标、mac 上多一个 bundle、多一套签名；两个程序同时写同一个 JSON 的并发/版本问题要另定 |
| ② **主二进制在 guest init 之前弹原生对话框**（仅当配置缺失/无效且无 CLI/env） | **复用已链接的 SDL3**：`SDL_ShowOpenFolderDialog` / `SDL_ShowMessageBox`（`out/vcpkg_installed/x64-windows/include/SDL3/SDL_dialog.h`、`SDL_messagebox.h` 都在，SDL **3.4.18**；两平台同一份代码，无 `#ifdef`）≈ 60–100 行 | 要把 `SDL_Init(VIDEO)` 提到目录解析之前（现在在显示 bring-up 里）；无 GPU 机器上对话框可能起不来（但那种机器本来也跑不了游戏） |

**结论（2026-12-02 选型评估后改判）：v1 = 三段式，不引通用组件库。**

1. **载入校验**：`amayui.json` + CLI/env 解析 → 逐键校验（`game_dir` 存在且含 `AGE.EXE`；`appdata.mode` 合法）；坏了 **exit 2** 并说清哪个键。
2. **自绘模态小窗**（仅在"配置缺失/无效且无 CLI/env"时弹）：控件只有**目录选择器**（`SDL_ShowOpenFolderDialog`）+ 勾选 / N 选一 / 焦点环 / 错误行；
   文本复用 `font.cpp` 的 freetype + Amayui CN（与游戏同字形），HiDPI 复用 `ensureProcessDpiAware()`。代价 ≈400–700 行（新 `src/ui/config_ui.*`）+ 载入 ~200 行；
   **+0 端口 / +0 DLL / +0 条款**。
3. **引库判据**（任一成立才换 `SDL3 + Dear ImGui`，MIT、静态库、0 DLL）：① 可见设置项 **> 12**（v1 = 7）② 需要滚动 / 分组 / 多标签
   ③ ≥3 个自由文本输入框或需要 a11y ④ v1.5 的**插件动态 schema 段**进原生界面（项数无上界）。
   ★ 反向硬门槛：**a11y 与系统输入法候选窗定位自绘做不到**（不是不够好）⇒ 一旦成为硬需求就必须走原生控件（那时 `wxWidgets` 回归首选）。
   选型依据与代价（wx = 7 个新端口 / 约 10–15 个新 DLL / 体积 ×4 / `clang-cl /W4 /WX` 未实测）见 `docs/03-emulator/native-ui-toolkit.md`。

**两条硬口径**：① 配置界面必须在 **guest init 之前关窗销毁**，⛔ 不许出现第二套窗口 / 事件循环；
② `ensureProcessDpiAware()` 必须在**任何 `SDL_Init` 之前**调一次。⚠ `SDL_ShowOpenFolderDialog` **只起线程跑系统对话框、不要求视频层**；
**失败回退**：任何时刻 `--game-dir` 都还能直接起（跳过界面），⛔ 不许"猜一个目录先跑起来"。无视频层 / `--no-ui` /
关键键缺失 ⇒ exit 2 + 一行指路（"用 `--game-dir`，或按 `安装说明.md` 填 `<exeDir>/amayui.json`"），⛔ 不等待输入。

**开发 / 测试不变量**（两个 target 形态下只剩三条）：

1. **CLI target 一个字节都不变**：不读配置、不弹窗、不加载 GUI 代码路径 ⇒ 现有 CTest 与 dev 用法逐位不变（这是选两个 target 的主要理由）；
2. **GUI target 自己要有 CI 覆盖**：最低一条 CTest 跑它的**非交互**分支（`--no-ui` 或等价），断言 exit 码 + 一行 stdout；⛔ 不靠人工点击，
   否则就变成"发行入口的代码路径 CI 从不执行"（`entry-binary.md` §① 里那条被否掉的理由）；
3. 判据 P2：GUI target + `--no-ui` + 显式 `--exe`/`--game-dir` ⇒ 语义指纹与 CLI target 同 argv **逐位相同**（证明 core 只有一份）。

---

## 5. "裸日文资源 + 随包 bundle 汉化资源"：VFS 现在能不能直接做？

**现状**：VFS 只有三层，且**没有读侧 bundle 层**（`vfs.h:218-238` 的解析顺序）：
① exe overlay（只对 `AGE.EXE` 一个文件，`setExeOverlay`）② **写**影子 `<appdata>/Game`（`vfs.h:136-155`；读侧"整条影子路径存在才命中"，`vfs.cpp:1370-1387`）③ 安装树。

**结论：可行到"BIN + AGF + 字体"三件；AGERC 不行；代码上缺三块。**

| 缺什么 | 具体 |
|---|---|
| **读侧层** | 新增 `Vfs::setBundleDir`，插在 **影子之后、安装树之前**（优先级：exe overlay > 影子 > bundle > 安装树）。理由：影子是引擎自己写的东西（存档/配置），必须最高；bundle 是发行方给的只读件，必须压过玩家安装根里的旧同名文件（否则上一版汉化残留会赢）。`find()` 的合并（`vfs.cpp:1617-1813`）也要加这一侧；正/负解析缓存的失效钩子已由 `invalidatePathCache` 覆盖（`vfs.h:323`），bundle 在启动时装配一次即可 |
| **清单 + 缺件硬错** | `resources/manifest.json`（每件 `rel`/`sha256`/`size`）。启动时逐条 resolve + 比对 sha：**缺一件 ⇒ exit 2 并列出缺哪些**（⛔ 不静默回退日文）。清单由打包工具**从真源派生**（BIN 集合 = `patch.json` 的 keys、AGF = 配方集合、字体 = 两份），⛔ 不手维护 |
| **字体随包** | 见 #8：目前**没有**运行期指定主 face 的开关，`fonts/` 放进去也没人读 ⇒ 必须同时加 `font.face`（§4） |
| **玩家怎么指定游戏目录** | 配置文件（§4）为主，首次启动的文件夹选择器为入口；CLI 仍可用（自动化的唯一入口）。**不需要 GUI 选择器变体**——② 那一支已经把"选目录"覆盖了 |

**两个不能忽略的边界**（都会变成"玩家看到日文/看到弹框"）：

1. **AGERC.DLL 版本耦合**：`SYS4INI.BIN` 的 `RCVERSION` 与 AGERC 的 `FileVersion` 不等 ⇒ 引擎弹「AGERC.DLLのバージョンが異なります」并退出（`kernel32_version.cpp:11-24`）。而 `SYS4INI.BIN` **是压缩/加密的**、我们读不出 `RCVERSION`（本机实测：ASCII / UTF-16 都搜不到）⇒ **运行时无法判定玩家版本**。⇒ v1 **不 bundle AGERC**（主菜单保持日文，其余全中文），把它当作"确认过版本后再发"的后续项。
2. **BIN/AGF 的版本前提**：整份替换（不是 diff）⇒ 玩家安装版本与译文基线不同时，**不会报错，只会内容对不上**（`patch.json` 的 `baseSha/resultSha` 只在**构建期**校验，`tools/release.md:23`）。⇒ 清单里额外记一份"基线指纹"（如 `SYS4INI.BIN` 的 size+sha，若可读）或至少在 README 写明支持的游戏版本。

---

## 6. 与 `tools/release.mjs` 的边界：**新开 `tools/package.mjs`**

| | `tools/release.mjs`（现有） | 新的 `tools/package.mjs` |
|---|---|---|
| 输入 | `data/translations/patch.json` 的 keys + 基线（`gameInstall`）+ 入库 AGF/AGERC/字体（`tools/release.md:19-29`） | `apps/emulator-lift/out/gui-stage` 的 **CMake install tree**（mac 完整 `.app` / win `AGE-CN.exe`）+ `out/` 的 DLL 闭包 / `lift_pin.h` / RC + 同一批翻译件 |
| 输出 | `dist/install/`（测试树）与 `dist/patch/<ver>.zip`（**补丁包**，`release/README.md:22`） | `dist/release/<ver>/<platform>/AmayuiCN-…` 与 `dist/release/<ver>/AmayuiCN-…-<platform>.zip`（**发行包**） |
| 不变量 | 与 `patch.json` 键集一致、`resultSha` 逐支复核、CHANGELOG 版本节 ⇒ zip 名（`tools/release.md:98-100`） | 二进制/DLL 闭包完整、无 `*.pdb`/`*.lib`、mac `.app` 原样复制自 install tree（package 对最终 app 签一次）、`manifest.json` 的 sha 与文件一致 |

**为什么不在 `release.mjs` 里加一个 `--binary` 档**：① 它的模型（`tools/lib/release.mjs`）以"变更集"为中心，硬不变量是**译文完整性**；二进制包关心的是**链接闭包**（`build.ninja:1875` 的 `LINK_LIBRARIES` 派生 DLL 名单）与**bundle 原样复制 + package 最终签名**，两套判据混在一个 `describe` 里会互相污染；② 输出形态不同（补丁包无目录树、`.app` 是有结构的 bundle）；③ `pnpm tools` 的域是"一个域一件事"（`release` = 翻译补丁）。
**共用**：`tools/lib/zip.mjs`（确定性 zip：固定时间戳/条目序/无 `generatedAt`）、`release/CHANGELOG.md` 的版本解析（`changelogVersion`）、以及"缺件就退出码 1 且一个文件都不落"的写法。⚠ `dist/` 下分目录（`dist/patch/` vs `dist/release/`），互不覆盖；`package.mjs` **只读** `out/`（含 `out/gui-stage`），⛔ 不构建。

---

## 7. 未决问题（要用户裁决）

1. **执行源 PE 的再分发**（§1 #2）：包必须带 1,746,944 B 的拆壳 `AGE.EXE`，那是游戏代码。要么接受随包（体积+版权口径），要么先做"首启解壳"（新单，且要动 §12.5 的 pin 口径）。
2. **win 是否随包 VC 运行库** —— **已裁决（2026-12-03）**：v1 **不随包**，打包只 warn（玩家需装 vc_redist；"126"这类报错写进安装说明）。
3. **图标版权**：源图从哪来（自绘 / 从 `AGE.EXE` 的 `RT_GROUP_ICON` 提取）。提取 = 用游戏美术资产，需要口径。★ RC agent 与 `.icns` 必须用**同一张**源图。
4. **mac 是否出 x64 / universal** —— **已裁决（2026-12-03）**：**只出宿主架构**（本机 = `macos-arm64`），Intel 另发同一个 x64 `.app`，⛔ 不做 universal。
5. **设置界面**：本设计选"主程序内嵌、配置缺失时弹 SDL 原生对话框"；若要独立 `amayui-settings`，请说（多一个 target/图标/签名）。
6. **AGERC 与 `SYS4INI.BIN` 的版本口径**（§5）—— **已裁决（2026-12-03）**：v1 **不 bundle AGERC**（主菜单日文），版本检测 / 限版本分发留作后续项。
7. **`CFBundleIdentifier` / 产品名**（`dev.amayui.cn.emulator` / `AmayuiCN`）与 win exe 文件名（`AGE-CN.exe`）—— **已裁决（2026-12-03）**：按这三个值落地；mac 主可执行名 = `AGE-CN`。定了就不再改。
8. **`appdata` 缺省**（**已裁决 2026-12-02**）：发行版**必填**，⛔ 不支持 `install`；缺/无效 ⇒ **`<distRoot>/AppData`**（二进制旁边，缺目录就建、建不了 exit 2）。`system`（与真机存档互通）仍待实现，作为设置界面里的可选项。

---

## 8. 发行包实机 QA 读数（2026-12-04 / win32）—— **历史快照（过去时）**

> ★ **这一节是过去时的读数快照**：记录 2026-12-04 那一次 win32 QA。当时发行入口是
> `out/emulator-lift-gui.exe`、mac 签名由 package 自己做；**现行口径已改为 CMake install tree
> （`out/gui-stage`）+ package 负责 mac ad-hoc 签名**（见 §2/§3）。下面的命令与读数只用于
> 复核那一次运行，⛔ 不是当前打包口径、⛔ 不是门禁。

> 口径：`E:\Projects\amayui-re` · win32 · `windows-x64`（RelWithDebInfo）· **`LIFT_AOT_CORE_DLL=ON`**（core DLL 形状）。
> "玩家布局" = 把发行 zip 解包到 `%TEMP%` 下的一个新目录，`--game-dir` 指向**真实安装树**，`--appdata` = 包内
> `AppData`，零点击跑固定墙钟。下面全是**那一次 QA 的读数**（命令 + 口径 + 日期），⛔ 不是关于发行包体积/耗时的断言。
> ⛔ 这不是门禁：实机 QA 只作读数记录，没有对应 CTest。

### 8.1 打包（一条命令 + 产物读数）

| 项 | 读数 |
|---|---|
| 命令 | `node tools/package.mjs --build --platform win64 --write` |
| 退出码 / 墙钟 | **0** / **12.87 s** |
| zip | **47,165,203 B** |
| 分发根 | **491 个文件 / 134,911,197 B** |

### 8.2 包内形状（逐条核对，不是目测）

- `resources/plugins/index.json`：**恰 1 条** `field-point-visible`，`sha256` = **入口字节**的 sha（与 `release/plugins.json`
  的 allowlist 一致）。
- 插件模块图：`resources/plugins/settings.ts` + `resources/plugins/lib/**` 的相对布局与开发树一致（入口 import 不悬空）。
- `resources/manifest.json`：**477 条** = 453 BIN + 10 AGF + 2 字体 + 1 `AGE.EXE` + 11 插件；逐条 sha256 / size
  与包内文件一致。
- `emulator-lift-aot-core.dll` 在**包根**（与两个 exe 同级；它的 vcpkg 依赖也在包根，加载路径不依赖外部 PATH）。

### 8.3 玩家布局运行（3 次，零点击）

固定开关：`--no-ui --log-level info --time-limit 60 --skip-logo`。

| # | 布局 | exit / 墙钟 |
|---|---|---|
| 1 | 启用随包插件 | **0** / **61.98 s** |
| 2 | `disabled:["field-point-visible"]` | **0** / **62.35 s** |
| 3 | 全新解包 + 禁用 | **0** / **61.73 s** |

三次都：`[bundle] 477 件 / 107.0 MiB ⇒ 全部一致`、`pin checked=yes`；**没有** exit 2 / 缺件 / sha 不符。

### 8.4 装载证据（原文）

- stderr：`emulator-lift-gui: [plugin] 自动装载：随包 1 / 用户 0（disabled 0 / user_enabled 0）`
  + `[plugin field-point-visible] info: ctx.at script=DRAWOBJ.BIN pos=0x3C handle=1`
- stdout：`plugin: settings` / `plugin: field-point-visible`
- `AppData/plugin-config.json` 出现 `settings.schema.field.point-visible`（owner = `field-point-visible`）。

### 8.5 稀疏禁用与配置写入

- 禁用后上面三条插件输出**全部消失**；**全新解包 + 全新 `AppData`** 时 `plugin-config.json` **不生成**
  （排除"旧域保留"那条解释）。
- ★ 全禁用时连"自动装载"那行 readout 也**静默**（只在真的装了东西时才打）⇒ 排查时⛔ 别误判成"清单没读到"。
- `--no-ui` **不写** `amayui.json`：三次运行前后它的 sha256 逐字相同。

### 8.6 零污染（QA 可读的前提）

`dist/install` / `.appdata` / `saves` 在三次运行前后**文件数 + 字节数完全相同**；guest 的 `$$AGE.TMP` / `SAVE*`
全落包内 `AppData`，没有写进安装树或用户存档目录。

### 8.7 两条观察（只登记，不作结论）

1. **发行二进制里烘进了构建机绝对路径**：`LIFT_ADV_OVERLAY_DIR` 在包里指向构建机的 `dist/adv-overlay`
   ⇒ 只在**恰好有那个目录的机器**上命中；玩家机上不命中、也**不 exit**。本轮只登记这条事实（未改打包器）。
2. **`--no-ui` 下窗口仍然开**（`window=visible`），只是不弹配置界面：`--no-ui` 省的是对话框，不是窗口 / 呈现。

---

## 附：本次分析的读数（可复核）

```text
apps/emulator-lift/out: emulator-lift-aot.exe 16,443,392 B (+ .pdb 41,250,816 / .map 12,354,869)
out/*.dll: SDL3 2,497,536 · Zydis 577,024 · freetype 707,072 · libpng16 197,632
           z 91,648 · bz2 75,776 · brotlicommon 137,728 · brotlidec 52,224   (合计 4,336,640)
corpus/assets/fonts/Amayui-CN_cnjp{, -Bold}.ttf: 24,133,900 + 23,978,368 = 48,112,268
corpus/assets/age/AGE.EXE__dumped.sectfix.EXE: 1,746,944   pin 1937f086…  entry 0x004EDBDE
corpus/assets/agerc/AGERC.DLL: 848,896   FileVersion(UTF-16, 实测) 39.1.0.0
dist/install: 542 项（含 SYS4INI.BIN 446,558 / AGERC.DLL 848,896）
SDL 3.4.18：SDL_dialog.h / SDL_messagebox.h 存在 ⇒ SDL_ShowOpenFolderDialog / SDL_ShowMessageBox 可用
rg 'SDL_SetWindowIcon' apps/emulator-lift/src → 0 命中；rg '--log-file|freopen' → 0 命中
rg 'patch\.json|translations' apps/emulator-lift/src → 0 命中（运行时不懂汉化产物）
appdata 三档的 shim 证据：shell32.cpp:20-38（CSIDL 0x1A/0x1C/0x05 → Roaming/Local/Documents）
  · shell32.cpp:96-101（无 --appdata ⇒ E_ACCESSDENIED 0x80070005，⛔ 不回退宿主 AppData）
  · dynamic_exports.cpp:36-38（引擎 major>4 只走 SHGetFolderPathA，无回退 ⇒ 写 SYS4REG.INI 到安装树）
  · vfs.h:111-113（"引擎拿不到 LOCALAPPDATA、回退到安装目录"是既有缺陷链的成因记载）
  · vfs.cpp:887（setAppDataDir 无条件删 <appdata>/Local/Temp —— 指向真 AppData 会删真实 Temp）
  · links/install 里没有 SYS4REG.INI / *.INI（dev 运行一律带 --appdata ⇒ 走的是 custom 档）
```
