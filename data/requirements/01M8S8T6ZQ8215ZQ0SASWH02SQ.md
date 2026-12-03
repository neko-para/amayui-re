# 发行阻塞 · VFS 缺读侧 bundle 层与 resources/manifest.json 缺件硬错（裸日文 + 汉化叠加）

- id: REQ-01M8S8T6ZQ8215ZQ0SASWH02SQ
- type: req
- status: done
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- verify: apps/emulator-lift/tests/bundle_layer.cpp#manifest-missing-listing
- tags: [emulator-lift, release, vfs]

## 一句话

要把"玩家只提供裸日文资源、随包 bundle 汉化资源"做成产品能力，VFS 还缺**读侧 bundle 层**与**清单缺件硬错**；
现在运行时**完全不认识**汉化产物（`rg -n 'patch\.json|translations' apps/emulator-lift/src` = **0 命中**），
汉化只靠"BIN/AGF 裸文件放安装根、引擎先试外围文件"（`kernel32_file.cpp:1075`）。

## 现状（2026-12-02 取证，见 `docs/03-emulator/release-packaging.md` §5）

- 解析顺序只有三层：① exe overlay（只对 `AGE.EXE`，`setExeOverlay`）② 写影子 `<appdata>/Game` ③ 安装树（`vfs.h:218-238`）。
- 缺：读侧 bundle 层、`resources/manifest.json` 的缺件判据、主字体运行期开关（另有单）。

## 已实施（2026-12-03）

- 读侧 bundle 层（`Vfs::setBundleDir` / `resolveBundleFile`，优先级 exe overlay > 影子 > **bundle** > 安装树）· `find()` 三侧合并 · 写侧 copy-up（bundle → 安装树）与 bundle-only 拒绝 · `resources/manifest.json` 缺件/大小/sha 全列 + exit 2。
- ★ 发行布局：BIN/AGF **摊平到 `resources/` 根**（= guest 根），不再有 `resources/BIN|AGF` 子目录；`resources/age/AGE.EXE` 与 `manifest.json` 保留。守卫：`bundle-layer` 的 `manifest-missing-listing` / `bundle-wins-install` / `write-side`，端到端 `bundle-manifest-exit2`。

1. **读侧 bundle 层**：`Vfs::setBundleDir(<exeDir>/resources)`，插在**影子之后、安装树之前**
   （优先级：exe overlay > 影子 > bundle > 安装树）。理由：影子是引擎自己写的（存档/配置）必须最高；bundle 是发行方只读件，
   必须压过玩家安装根里的旧同名文件（否则上一版汉化残留会赢）。`find()` 的合并（`vfs.cpp:1617-1813`）也要接这一侧。
2. **清单**：`resources/manifest.json`（每件 `rel`/`sha256`/`size`）；启动时逐条 resolve + 比对 sha；
   **缺一件 ⇒ exit 2 并列出缺哪些**（⛔ 不静默回退日文）。清单由打包工具从真源派生（BIN = `patch.json` 的 keys、AGF = 配方集合、字体 = 两份），⛔ 不手维护。
3. **与 CLI/配置的关系**：bundle 目录是配置键 `bundle_dir`（缺省 `resources`），⛔ 不猜 cwd。

## 边界（v1 明确不做）

- **AGERC.DLL 不 bundle**：`SYS4INI.BIN` 的 `RCVERSION` 与 AGERC 的 `FileVersion`（39.1.0.0）不等 ⇒ 引擎弹
  「AGERC.DLLのバージョンが異なります」并退出（`kernel32_version.cpp:11-24`），而 `SYS4INI.BIN` 是压缩/加密的、运行时读不出 `RCVERSION`
  ⇒ 无法判定玩家版本。主菜单保持日文，其余全中文。
- BIN/AGF 是**整份替换**（不是 diff）：玩家游戏版本与译文基线不同时**不会报错、只会内容对不上**
  （`patch.json` 的 `baseSha/resultSha` 只在构建期校验）⇒ 清单里记基线指纹，或在安装说明写明支持版本。

## 判据

- 缺件 ⇒ exit 2 并列出缺哪些；同名文件冲突 ⇒ bundle 赢（守卫：夹具里放一份旧汉化到安装根、bundle 放新的，断言读到新的）。
- 🚧 守卫待定：需要新的 CTest（夹具 VFS + 两个临时目录），⛔ 不断言具体文件名清单。
