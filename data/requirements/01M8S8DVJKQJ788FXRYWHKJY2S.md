# 发行产物：win zip · mac 非沙盒 .app · exe 的 RC 图标 · VFS 叠加汉化资源

- id: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- type: req
- status: doing
- parent: REQ-01M7JHSCSEX4Q58YPY462RNJQW
- tags: [emulator-lift, release, packaging]

## 一句话

把 `emulator-lift-aot` 从"编译完直接跑裸二进制"变成**可分发产物**：win32 走 **zip**（⛔ 不做 msi / 安装器）、
macOS 打成**非沙盒 `.app`**（资源目录与 win 同构，**app 不自包含游戏资源**），win 的 exe 嵌 **RC 图标（真机图标）**。

## 已裁决（用户 2026-12-02）

- win：**zip 分发**，解压即用；不需要安装流程。
- mac：二进制 + 资源打成**标准 `.app`**；**非沙盒**；资源结构与 win 保持一致（⛔ 不做 app 自包含）。
- 图标：win 用 **RC 嵌真机图标**（多尺寸 `.ico` + VERSIONINFO）；mac 用标准 `.icns`。
- ★ 因为 AOT 臂的 shim 有 **VFS**，允许一种交付方式：**玩家只提供裸日文资源，随包 bundle 汉化资源（BIN/AGF/AGERC/字体），运行时由 VFS 叠加**。

## 拆分与进度

| 件 | 状态 | 落点 |
|---|---|---|
| 隐式依赖盘点 + 初步设计 | 做中 | 草稿 `.tmp/release-packaging/design.md`（机器本地）→ 定稿落 `docs/` |
| win exe 的 RC 图标 + VERSIONINFO | 做中 | `apps/emulator-lift/assets/win/**` + CMake `WIN32` 段 |
| mac `.app` 布局 / Info.plist / icns | 未做 | 设计先出，实施另单 |
| win zip 打包脚本 | 未做 | 与现有 `tools/release.mjs` 的边界待裁（它是**翻译补丁包**，不是模拟器包） |
| VFS "裸日文 + 叠加汉化" | 未做 | 依赖设计结论（覆盖优先级 / 缺件必须响亮报错，⛔ 不许静默回退日文） |

## 已知约束（写在这里防止实施时踩）

- 从 **Finder 双击**（无 cwd、无 argv）与从**解压目录双击**是两种不同情形：现在哪些路径解析会失败，设计必须逐条回答。
- win 的 `out/` 里有 `brotlicommon.dll` / `brotlidec.dll` / `bz2.dll` 等**运行时 DLL** ⇒ 是否随包要写进设计。
- mac 的宿主二进制是 **x64** ⇒ Apple Silicon 上要走 **Rosetta**；`LSArchitecturePriority` 与首次启动提示是设计的一部分。
- 未公证的 `.app` 会被 Gatekeeper 拦 ⇒ 安装说明必须给 `xattr -dr com.apple.quarantine` 一类的明确步骤（口径像 `release/安装说明.md`）。
- **图标版权**：图标取自游戏 exe ⇒ 再分发口径由用户裁决（⛔ 不在本单里替用户决定）；报告里要带来源 exe 的 sha256。

## 判据

- 设计：依赖清单**每条带 `文件:符号` 或命令读数**；给出 win zip 与 mac `.app` 的目录草案；列出未决问题。
- RC：`llvm-readobj --coff-resources` 能看到 `RT_ICON` / `RT_GROUP_ICON` / `RT_VERSION`；`/W4 /WX` 零警告；`ctest` 155/155 不受影响。

## 未做

- 不决定是否公证 / 是否随包 vc runtime / 图标再分发口径（要用户裁决）。
- 不改 `release/CHANGELOG.md` 规格；不改现有翻译包打包链。
