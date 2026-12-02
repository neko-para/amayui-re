# `emulator-lift-aot` 可分发产物 —— 设计（2026-12-02）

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
| 4 | **appdata / 存档** | **三档，见 §4**。现状只有两档：不给 `--appdata` ⇒ `SHGetFolderPathA` 返 `E_ACCESSDENIED`（`shell32.cpp:96-101`，⛔ 不回退宿主 AppData）⇒ 引擎自己回退、把设置/存档写进**安装树**（`dynamic_exports.cpp:36-38` 记的就是这条：`set:RegFilePath` 相对路径 ⇒ `SYS4REG.INI` 落安装树）；给 `--appdata` ⇒ 伪造前缀 `<appdata>/{Roaming,Local,Documents}`（`vfs.h:115-121`）+ 影子 `<appdata>/Game`（`vfs.h:141-148`）+ **每次启动清空 `<appdata>/Local/Temp`**（`vfs.cpp:887`）。存档落 `<appdata>/Local/Eushully/天結いキャッスルマイスター/SAVE/`（`saves/README.md`；`Local` ← `CSIDL_LOCALAPPDATA 0x1C`，`shell32.cpp:20-38`） | 换机：`install` 档存档跟着游戏目录、`custom` 档跟着 appdata 目录、两者**都不与真机存档互通**；`install` 档若游戏在只读位置 ⇒ 写全失败 | 玩家选（§4）；**缺省档 = 待裁决**（§7-8）。真机常态那档（`system`）**现在没有实现** |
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
  AGE-CN.exe                     ← **GUI target**（§4；打包时改名，⛔ 不在源码里）；CLI target 不进包
  SDL3.dll Zydis.dll freetype.dll libpng16.dll z.dll bz2.dll brotlicommon.dll brotlidec.dll
  amayui.json                    ← 便携配置（§4），带注释字段 = 空模板
  fonts/Amayui-CN_cnjp.ttf  fonts/Amayui-CN_cnjp-Bold.ttf
  resources/age/AGE.EXE          ← **执行源 PE**（pin 的那一份，1,746,944 B）
  resources/BIN/*.BIN            ← 汉化脚本（= patch.json 的 keys，release.mjs 已能产出）
  resources/AGF/*.AGF            ← 汉化 UI（= corpus/assets/ui-agf/*.AGF）
  resources/manifest.json        ← 清单：每条 {rel, sha256, size, 来源}（§5 的缺件判据）
  安装说明.md  CHANGELOG.md
```

* **玩家提供**：只有游戏安装目录（ALF / `SYS4INI.BIN` / 原版 `AGERC.DLL` / `AGE-EXTEND.TTF`）。⛔ 包里不复制游戏。
* **必须随包**：#2 执行源 PE · #8 两份字体 · #12 八个 DLL · #11 翻译件。**不随包**：`*.pdb`（41 MB）、`*.map`（12 MB）、`*.lib`/`*.obj`/`*.ll`、`vcpkg_installed/`、`config.json` 以外的一切生成物。
* **DLL 放同目录**（Windows 先搜 exe 目录）⇒ 不写注册表、不改 PATH，符合"解压即用"。
* **README / 安装说明**放根目录（同现有 `release/安装说明.md` 的位置语义）；`安装说明.md` 的步骤从"复制 BIN/AGF/AGERC 到游戏目录 + 装字体 + LE 启动"改成"解压 → 双击 `AGE-CN.exe` → 选游戏目录"，**不再需要 LE、不再需要装字体、不再需要改字体的游戏内设置**（字形一律来自宿主 Amayui CN，名字只是标签 —— `gdi32_font.cpp:392-393`）。
* **RC 里还该有什么**（另一 agent 实现，这里只定内容）：① `RT_GROUP_ICON` 多尺寸 **16/24/32/48/64/128/256**（单一源图派生）；② `VERSIONINFO`：`FileVersion`/`ProductVersion` **取自 `release/CHANGELOG.md` 的版本节**（与 zip 名同一真源）、`CompanyName`/`ProductName`/`OriginalFilename`/`LegalCopyright`；③ `manifest`：只写 `asInvoker` + `longPathAware`。⛔ 不写 `dpiAware`（SDL3 运行期自己设，两处各说一套必漂；本仓 `rg -i dpi` 在 `src/` 的命中全是 `readPin` 误匹配）；⛔ 不加 `activeCodePage=UTF-8`（未验证，CRT 窄接口会换码页）。
* ★ 图标是**玩家唯一看到的图标**：本仓无 `SDL_SetWindowIcon`（`rg` 0 命中）⇒ 任务栏用的是 exe 的 RC 图标。

---

## 3. mac `.app` 草案

★ **分发形态也是 zip，玩家看到的仍然是一个目录**（用户 2026-12-02 口径）：`.app` 只装**最小静态件**，
资源（`fonts/` `resources/` `amayui.json`）放在 **`.app` 旁边的分发根**，与 win 完全同构。

```
AmayuiCN-v<X.Y>-macos-arm64/            ← 分发根（zip 解开后就是这个目录）
  AmayuiCN.app/Contents/                ← 只装最小静态件
    Info.plist
    MacOS/AGE-CN                        ← **GUI target**（**按宿主架构原生编译**：Apple Silicon = arm64）
    MacOS/libSDL3.dylib … libZycore.dylib（9 个 dylib，`@executable_path`）
    Resources/AppIcon.icns              ← 唯一放在 Resources 的东西（图标）
  amayui.json                           ← 与 win 同名同格式（可写；**不在 bundle 内** ⇒ 不碰封条）
  fonts/…  resources/…                  ← 与 win 逐项同构
  安装说明.md  CHANGELOG.md
```

★ **资源根（两平台统一）**：`distRoot()` = mac 且 `exeDir` 在 `*.app/Contents/MacOS` 下 ⇒ 取 **`.app` 的父目录**；否则 `= exeDir`。
⛔ 不把资源放进 `Contents/Resources/`（Apple 惯例），因为那会让两平台的目录结构分叉、且必须新加 `--bundle-root` 一类开关。
⚠ 玩家把 `.app` 单独拖进 `/Applications`（丢了兄弟目录）⇒ 必须**响亮报错**（"包不完整：缺 fonts/ 或 resources/，请保留整个目录"），⛔ 不许静默用空资源跑。
★ 附带收益：配置写在 bundle 外面 ⇒ **不破坏 ad-hoc 封条**（`codesign --verify --deep --strict` 不受玩家改配置影响）。

* **架构**：`macos-arm64` preset = `VCPKG_TARGET_TRIPLET=arm64-osx`（`CMakePresets.json`），IR 与宿主架构无关、上一轮已在 arm64 原生跑过（shape `split8-O2-lto-abi`）⇒ **不做 Rosetta**，`Info.plist` 不写 `LSArchitecturePriority`。
  **universal 结论：不做**。代价 = 两个 triplet（`arm64-osx` + 无现成 preset 的 `x64-osx`）× 两棵树构建 × 每个二进制与**每个 dylib** 都要 `lipo` 后才能签一次；而收益只覆盖 Intel Mac。要支持就**另发一个 x64 `.app`**（同一条流水线，只换 triplet），代价线性且可控。
* **Info.plist 必需键**：`CFBundleIdentifier`（`dev.amayui.cn.emulator`，待定）· `CFBundleName`=`AmayuiCN` · `CFBundleExecutable`=`AGE-CN` · `CFBundlePackageType`=`APPL` · **`CFBundleIconFile`=`AppIcon`**（不带扩展）· `CFBundleShortVersionString`=（CHANGELOG 版本节）· `CFBundleVersion`=（纯数字构建号）· **`LSMinimumSystemVersion`=`12.0`**（arm64 本身要 11+，12 是保守下限）· **`NSHighResolutionCapable`=true** · **`NSSupportsAutomaticGraphicsSwitching`=true**。
* **非沙盒**：无 entitlements、无 `com.apple.security.app-sandbox`；dylib 走 `@executable_path`（打包时对每个 dylib 做 `install_name_tool -add_rpath @executable_path` / 改写 `@rpath` 安装名）。
* **签名 = ad-hoc、不公证**：先签 `Contents/MacOS/*.dylib`，再整包 `codesign --force --deep --sign - AmayuiCN.app`；`codesign -dv --verbose=2` 只应看到 `Signature=adhoc`。改任何资源都要**重签整包**（ad-hoc 成本≈0）。
* **Gatekeeper**：未公证 ⇒ 首次启动被拦。安装说明写：① `xattr -dr com.apple.quarantine /Applications/AmayuiCN.app`（从 zip 解出来的必然带隔离标记）；② 若仍被拦：**系统设置 → 隐私与安全性 → "仍要打开"**（macOS 15 起 Apple 移除了 ⌃点按→"打开"的绕过，老系统仍可用）。提示原文是「"AmayuiCN" 无法打开，因为 Apple 无法检查其是否包含恶意软件」——说明里**逐字**给出这句，让玩家认得出。
* **`.icns` 怎么来**：源图 `assets/icon/icon.png`（1024²，与 RC 用**同一张**）→ `iconutil --convert icns AppIcon.iconset`（需要 mac）。**win 上也能产出**：`.icns` 就是 `'icns'` 头 + 若干 PNG 块（`ic07`128 / `ic08`256 / `ic09`512 / `ic10`1024 / `ic11`32@2x / `ic12`64 / `ic13`256@2x / `ic14`512@2x），PNG 载荷自 10.7 起被接受 ⇒ 用 `tools/lib/icns.mjs`（几十行）在 win 上直接写出来，与 RC 的 `.ico` 共用一条源图流水线。**推荐后者**（打包机不需要 mac）。
* **资源目录同构**：资源根见上面的 `distRoot()` 规则（win = exe 目录；mac = `.app` 的父目录）。⇒ 两平台的 `fonts/` `resources/` `amayui.json` **逐项同构**，`exeDirOf(argv[0])`（`aot_main.cpp:60-65`）仍是 win 的直接来源；mac 只多一步"从 `Contents/MacOS` 上溯三层"。⛔ 不把数据塞进 `Contents/Resources/`（会让两平台分叉）。

---

## 4. 便携配置 + 设置界面（新增能力，必做）

**位置**：`<distRoot>/amayui.json`（win = exe 目录；mac = `.app` 的父目录，见 §3 的 `distRoot()`）—— **两平台同一个相对位置**，
且**在 bundle 外面** ⇒ 不碰 `.app` 封条、不需要 `~/Library/Application Support` 的副本（分发形态本来就是"一个目录"，用户 2026-12-02 口径）。
★ **两个 target**（用户 2026-12-02 裁决，见 `entry-binary.md` §⑥）：`emulator-lift-aot`（CLI，开发 / CTest）**永不读配置、永不弹窗**；
新 **GUI target** 才是发行入口，配置与界面只在它里面。⇒ 不再需要"发行标记门"，`out/` 里放什么都影响不到测试。
（可选的防误用：GUI 侧认 `<exeDir>/resources/manifest.json` 在场，缺了报"包不完整"。）写不进去（只读介质）⇒ 明确报错，不静默降级。

**格式**：严格 JSON（**JSON 不支持注释**；模板里用 `"_readme": [...]` 写说明，载入器忽略一切 `_` 前缀键）。
`nlohmann-json` 已在依赖里（header-only；`plugin_config.cpp` / `plugin_patch_index.cpp` / `control_ws.cpp` 已在用），
但 `aot_main.cpp` 今天**没有** include 它 ⇒ 新 TU 自己 include（"零新依赖"的依据是这一条）。

| 键 | 缺省 | 说明 |
|---|---|---|
| `schema` | `1` | 未知 schema ⇒ 硬错 |
| `game_dir` | 空 | 玩家游戏根。**相对路径按 exe 目录解析**，⛔ 不按 cwd |
| `exe` | `resources/age/AGE.EXE` | 执行源（pin 的那份） |
| `bundle_dir` | `resources` | 汉化资源叠加目录（§5） |
| `appdata` | **`custom`**（`<distRoot>/appdata`，便携） | `{"mode":"system"}` / `{"mode":"install"}` / `{"mode":"custom","path":"…"}` 三选一，语义见下表。★ 缺省裁决（父级，2026-12-02）：`custom` —— `install` 档会让插件配置失效（没有 `plugin-config.json`）且直接写玩家游戏目录；`system` 留作设置界面里的**可选项**（实现后出现） |
| `present` | `"window"` | 覆盖 `--present` 的缺省 headless |
| `audio` | `{"mode":"sdl","sound":true}` | 覆盖缺省的 off / 静音 |
| `font` | `{"face":"fonts/Amayui-CN_cnjp.ttf"}` | **主 face**（补 #8 的缺口） |

**`appdata` 三档**（真机常态 = 系统 AppData；取不到系统 AppData 时引擎才回退到安装目录 —— 这三档的 shim 语义已经在盘上，配置只做"选择"）：

| 档 | 语义 | 现在有吗 | 代价 / 风险 |
|---|---|---|---|
| `system`（**真机常态**） | `CSIDL_LOCALAPPDATA/APPDATA/PERSONAL` 直接映射到宿主真实 `%LOCALAPPDATA%` / `%APPDATA%` / `%USERPROFILE%\Documents`（`shell32.cpp:20-38`）；存档与真机**互通** | ❌ **必须新写**：唯一入口 `setAppDataDir` 只走"伪造根 + 影子"（`vfs.h:178-190`） | 要加一条"真实系统目录"映射分支，并**跳过** `vfs.cpp:887`（否则删真实 `%LOCALAPPDATA%\Temp`）；win 上共用玩家 AppData（写坏 = 真坏）；mac 没有 Windows AppData ⇒ 用 `SDL_GetPrefPath`（`~/Library/Application Support/…`） |
| `install`（**回退档**） | **根本不提供 AppData**（`--appdata` 为空）：`SHGetFolderPathA` 返 `E_ACCESSDENIED`（`shell32.cpp:96-101`，⛔ 不回退宿主 AppData）⇒ **引擎自己**回退，存档 + `SYS4REG.INI` 落**安装树**（`dynamic_exports.cpp:36-38`）。⚠ 不是"把 appdata 指到安装目录" | ✅ **现状缺省** | 直接写玩家的游戏目录（游戏装在只读位置 ⇒ 写全失败）；换安装目录 = 存档丢；**插件 `ctx.appdata`/`ctx.config` 全不可用**、`--vfs-cache-mb`/`--vfs-dir-index` 也不可用 |
| `custom`（**自定义目录**） | `--appdata <dir>`：把 `<dir>` 当成**一个伪造的 AppData 根**（`Roaming`/`Local`/`Documents` 前缀映射 + 写影子 `<dir>/Game` + **每次启动清 `<dir>/Local/Temp`**，`vfs.h:141-155`、`vfs.cpp:887`）⇒ 存档落 `<dir>/Local/Eushully/…`、安装树保持只读 | ✅ 现状 | 与真机存档**不互通**；"包内便携"用 `<exeDir>/appdata` 就是这一档。⚠ 把 `<dir>` 指成游戏目录 **≠ `install`**：会同时得到 AppData 视图 + `<gameDir>/Game` 影子，插件层还会拒绝（`plugin_appdata.cpp:144`） |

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
| 输入 | `data/translations/patch.json` 的 keys + 基线（`gameInstall`）+ 入库 AGF/AGERC/字体（`tools/release.md:19-29`） | `apps/emulator-lift/out/` 的**二进制与 DLL 闭包** + 同一批翻译件 + 图标/plist |
| 输出 | `dist/install/`（测试树）与 `dist/patch/<ver>.zip`（**补丁包**，`release/README.md:22`） | `dist/emulator/<ver>/AmayuiCN-…-win64.zip` 与 `…-macos-arm64.app.zip` |
| 不变量 | 与 `patch.json` 键集一致、`resultSha` 逐支复核、CHANGELOG 版本节 ⇒ zip 名（`tools/release.md:98-100`） | 二进制/DLL 闭包完整、无 `*.pdb`/`*.lib`、RC/VERSIONINFO/plist 的版本三处同源、`manifest.json` 的 sha 与文件一致 |

**为什么不在 `release.mjs` 里加一个 `--binary` 档**：① 它的模型（`tools/lib/release.mjs`）以"变更集"为中心，硬不变量是**译文完整性**；二进制包关心的是**链接闭包**（`build.ninja:1875` 的 `LINK_LIBRARIES` 派生 DLL 名单）与**产物签名**，两套判据混在一个 `describe` 里会互相污染；② 输出形态不同（补丁包无目录树、`.app` 是有结构的 bundle）；③ `pnpm tools` 的域是"一个域一件事"（`release` = 翻译补丁）。
**共用**：`tools/lib/zip.mjs`（确定性 zip：固定时间戳/条目序/无 `generatedAt`）、`release/CHANGELOG.md` 的版本解析（`changelogVersion`）、以及"缺件就退出码 1 且一个文件都不落"的写法。⚠ `dist/` 下分目录（`dist/patch/` vs `dist/emulator/`），互不覆盖；`package.mjs` **只读** `out/`，⛔ 不构建。

---

## 7. 未决问题（要用户裁决）

1. **执行源 PE 的再分发**（§1 #2）：包必须带 1,746,944 B 的拆壳 `AGE.EXE`，那是游戏代码。要么接受随包（体积+版权口径），要么先做"首启解壳"（新单，且要动 §12.5 的 pin 口径）。
2. **win 是否随包 VC 运行库**：`VCRUNTIME140.dll` / `MSVCP140.dll`（exe 字节里可见导入）。随包 = 解压即用但多两份 MS 的再分发条款；不随包 = 要求玩家装 vc_redist（多一步、且"126"这种报错玩家看不懂）。
3. **图标版权**：源图从哪来（自绘 / 从 `AGE.EXE` 的 `RT_GROUP_ICON` 提取）。提取 = 用游戏美术资产，需要口径。★ RC agent 与 `.icns` 必须用**同一张**源图。
4. **mac 是否出 x64 / universal**：本设计给"只出 arm64、Intel 另发一个 x64 app"；若要 universal，请确认能接受 ×2 构建 + 全量 `lipo`。
5. **设置界面**：本设计选"主程序内嵌、配置缺失时弹 SDL 原生对话框"；若要独立 `amayui-settings`，请说（多一个 target/图标/签名）。
6. **AGERC 与 `SYS4INI.BIN` 的版本口径**（§5）：v1 不 bundle AGERC（主菜单日文）可接受吗？还是必须先做版本检测/限版本分发？
7. **`CFBundleIdentifier` / 产品名**（`dev.amayui.cn.emulator` / `AmayuiCN`）与 win exe 文件名（`AGE-CN.exe`）——这两个名字会写进 plist / VERSIONINFO / README，定了就不再改。
8. **`appdata` 缺省选哪一档**（§4 三档，本设计不定）：`system` = 真机常态、存档互通，但要新写映射分支 + win 上共用玩家真实 AppData；`install` = 现状缺省、零改动，但写游戏目录且换安装目录丢档；`custom` = 便携自包含（包内 `appdata/`），但与真机存档不互通、且启动清 `<dir>/Local/Temp`。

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
