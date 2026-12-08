# 发行产物：win zip · mac 非沙盒 .app · exe 的 RC 图标 · VFS 叠加汉化资源

- id: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- type: req
- status: doing
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- tags: [emulator-lift, release, packaging]

## 一句话

把 `emulator-lift-aot` 从"编译完直接跑裸二进制"变成**可分发产物**：win32 走 **zip**（⛔ 不做 msi / 安装器）、
macOS 打成**非沙盒 `.app`**（资源目录与 win 同构，**app 不自包含游戏资源**），win 的 exe 嵌 **RC 图标（真机图标）**；
并引入**就地配置文件 + 单窗口设置界面**（用户要指定日文资源目录、选 appdata 模式）。

## 已裁决（用户 2026-12-02）

- win：**zip 分发**，解压即用；不需要安装流程。
- mac：二进制 + 资源打成**标准 `.app`**；**非沙盒**；资源结构与 win 保持一致（⛔ 不做 app 自包含）。
- ★ **不需要 Rosetta**：AOT 的 IR 架构无关，且已在 macOS arm64 原生跑过 ⇒ `.app` **按宿主架构原生编译**
  （arm64 出 arm64；Intel 另出 x64，是否 universal 待裁）。⛔ 不写 `LSArchitecturePriority` / Rosetta 提示。
- mac 签名 = **ad-hoc**（`codesign --force --sign -`），**不公证**；安装说明写"用户自行移除隔离标记"（`xattr -dr com.apple.quarantine`）。
- 图标：win 用 **RC 嵌真机图标**（多尺寸 `.ico` + VERSIONINFO）；mac 用标准 `.icns`。
- ★ 因为 AOT 臂的 shim 有 **VFS**，允许一种交付方式：**玩家只提供裸日文资源，随包 bundle 汉化资源（BIN/AGF/AGERC/字体），运行时由 VFS 叠加**。
- ★ 因为要指定资源目录 ⇒ **必然需要就地配置文件**；并已提供**单窗口设置界面**（见下节）。

## 配置文件与设置界面（用户口径 2026-12-02）

- ★ **2026-12-02 裁决：`appdata` 必填，⛔ 不支持 `install` 档**（不给 AppData ⇒ 引擎自己回退写安装树）。
  缺/无效 ⇒ **`<distRoot>/AppData`**（二进制旁边；缺目录就建，建不了 ⇒ exit 2）。`system`（与真机存档互通）待实现、作为设置界面可选项。
- ★ 已核事实：现在的 shim 恰好就是这三档 —— `apps/emulator-lift/src/win32-shim/shell32.cpp` 的 `shimSHGetFolderPathA`：
  有 `--appdata` ⇒ 返回 `<--appdata>/<sub>`；**没有 ⇒ `E_ACCESSDENIED`（并打 "⛔ 不回退宿主 AppData"）** ⇒ 引擎回退、存档落安装树
  = 场景 ②。⇒ **本仓缺省行为已经等于"真机取不到 AppData"那一档**。
- 配置文件：位置（与 exe / `.app` 同目录的便携式 vs 每用户）· 格式 · **与 CLI 参数的优先级**（`--game-dir`/`--install`/`--appdata` 覆盖配置？）·
  缺省值（选哪一档只列选项与代价，⛔ 不替用户定）· 坏配置必须响亮报错。⛔ 缺省不许"猜路径 / 猜 cwd"。
- 设置界面：现有内置 JS `settings` module 跑在 **guest 驱动的 UI 里**（要先进游戏画面）⇒ 首次启动没配好目录时无能为力。
  评估两种最小形态：① 独立小 exe / 小 app（`amayui-settings`）写配置；② 主二进制在 guest init 前开单窗口配置界面（仅缺配置/坏配置时）。
  约束：配置缺失时仍可用 CLI 起。★ 2026-12-04 用户裁决：单窗口多 tab 做不出来时可引依赖；实际选了 Dear ImGui + SDL3 Renderer（见子单）。

## 设计定稿

`docs/03-emulator/release-packaging.md`：运行时隐式依赖清单（17 条，每条带 `文件:符号` / 读数）· win zip 草案 · mac `.app` 草案 ·
便携配置与设置界面 · VFS 叠加汉化资源的可行度 · `tools/package.mjs` 与 `tools/release.mjs` 的边界 · 未决问题。

三条发行阻塞已拆成子单：**主字体运行期指定** · **缺 game-dir 时 exit 2（现在 abort）** · **VFS 读侧 bundle 层与清单缺件硬错**。

## 拆分与进度

| 件 | 状态 | 落点 |
|---|---|---|
| 隐式依赖盘点 + 初步设计 | ✅ 定稿 | `docs/03-emulator/release-packaging.md` |
| win exe 的 RC 图标 + VERSIONINFO | 已落地（GUI target 挂 RC；win 未编译验证） | `apps/emulator-lift/assets/win/**` + CMake `WIN32` 段 |
| 配置文件（格式/位置/优先级） | 已实施（`aot_app.cpp` / `app_config*`；GUI 读，CLI 不读） | 同文档 §4；缺省 `appdata = custom`（父级裁决：`install` 会让插件配置失效且直接写游戏目录） |
| 设置界面 | 已实施（v2 = 单窗口 +「启动」「设置」两个 tab；Dear ImGui；`config_window.*` / `config_ui.cpp`） | 同文档 §4（历史三段式快照） |
| **两个 target**：CLI + GUI（共享 core，GUI 启动即弹配置界面） | 已实施（`emulator-lift-app` + CLI/GUI） | 子单 `REQ-01M8S9WE3C9C5GHNPNBVF2E9MX` |
| 配置界面的**组件库选型** | 已定（v2 = Dear ImGui + SDL3 Renderer；v1 的“不引库”是历史） | 用户口径：不要 Qt 式渲染一致性；单窗口多 tab 优先，必要时可引依赖 |
| **插件标准配置 schema + 启动界面启停** | 已实施（`REQ-01M8S9QVY…` done；C1a/C1b/C2） | `docs/03-emulator/plugin-management.md`（随包/用户来源、`plugins` 启停、设置 tab 复选框；设置值仍在游戏内 HUD 设置页） |
| mac `.app` 布局 / Info.plist / icns | 已实施（`tools/package.mjs`） | 同文档 §3 |
| win zip 打包脚本 | 已实施（`tools/package.mjs`；本机 win 产物未验证） | 新开 `tools/package.mjs`（同文档 §6） |
| VFS "裸日文 + 叠加汉化" | 已实施（读侧 bundle + 清单硬错） | 子单（读侧 bundle 层 + 清单缺件硬错） |

## 已知约束（防止实施时踩）

- 从 **Finder 双击**（无 cwd、无 argv）与从**解压目录双击**是两种不同情形：现在哪些路径解析会失败，设计必须逐条回答。
- win 的 `out/` 里有 `brotlicommon.dll` / `brotlidec.dll` / `bz2.dll` 等**运行时 DLL** ⇒ 是否随包要写进设计。
- **图标版权**：图标取自游戏 exe ⇒ 再分发口径由用户裁决（⛔ 不在本单里替用户决定）；报告要带来源 exe 的 sha256。
- ad-hoc 签名的 `.app` 在 Gatekeeper 下首次启动会被拦（未公证）⇒ 安装说明必须给明确步骤，口径像 `release/安装说明.md`。

## 判据

- 设计：依赖清单**每条带 `文件:符号` 或命令读数**；给出 win zip 与 mac `.app` 目录草案；配置文件两档语义；未决问题 ≤5 条。
- RC：`llvm-readobj --coff-resources` 能看到 `RT_ICON` / `RT_GROUP_ICON` / `RT_VERSION`；`/W4 /WX` 零警告；`ctest` 155/155 不受影响。

## 未做

- 不决定是否公证 / 是否随包 vc runtime / 图标再分发口径 / mac 是否出 x64·universal（要用户裁决）。
- **项目名先预留**（产品名 / `CFBundleIdentifier` / win exe 名）：用户 2026-12-02 口径 —— 分发前定即可，不阻塞设计。
- 不改 `release/CHANGELOG.md` 规格；不改现有翻译包打包链。
- 2026-12-03 剩余：win 包实机冒烟 / CLI+GUI P2 资产档 parity / 启动界面手工 QA（`docs/03-emulator/plugin-management.md` §8；交互点击未自动化）。
