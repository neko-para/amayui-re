# `apps/emulator-lift/tools/` —— 开发工具（**不随发行包**）

本目录只放**开发 / 取证 / 构建后分析**用的脚本：它们不参与 emulator 的运行时，也不进发行目录。
发行包的运行时脚本仍在 [`../scripts/`](../scripts/README.md)（`plugins/` + `ui/`）。

| 落点 | 用途 | 怎么跑 |
|---|---|---|
| [`analysis/`](analysis/README.md) | AOT 生成物（`out/aot/*.ll`）的静态普查：`%st` 访问、region 划分、B 级模型 | `node apps/emulator-lift/tools/analysis/ir_census.mjs`（用法见同目录 README） |
| [`win/extract-icon.mjs`](win/extract-icon.mjs) | 从 Windows PE 抽 `RT_GROUP_ICON` / `RT_ICON`，写多尺寸 `.ico` | `node apps/emulator-lift/tools/win/extract-icon.mjs <exe> --list` |
| [`reign-move-profile.mjs`](reign-move-profile.mjs) | 控制层驱动 SAVE17 → REIGN 的移动 / 放置序列，用于 profile 卡顿 | `node apps/emulator-lift/tools/reign-move-profile.mjs --control-root <dir>`（两步，见 `docs/03-emulator/perf-reign-move.md` §2） |
| [`clean-appdata.sh`](clean-appdata.sh) | 重建本次私有 `--appdata`（复制 `saves/` 的存档，⛔ 不就地写） | `apps/emulator-lift/tools/clean-appdata.sh <appdata-dir>`（任意 cwd） |

## 口径

- ★ **开发工具不是门禁**：`analysis/*.mjs` 出的是**读数**，不进 `pnpm test` / `pnpm verify` / CMake；
  `reign-move-profile.mjs` 要一个已经起来的控制层实例，`extract-icon.mjs` 要一份 PE。
- ★ **相对路径按脚本自身位置解析**：`analysis/*.mjs` 从脚本向上找 `pnpm-workspace.yaml`（= 仓库根），
  `reign-move-profile.mjs` 用 `new URL(..., import.meta.url)` 找 `tools/emu-ctl.mjs` 与
  `scripts/plugins/lib/scene/REIGN.ts`；⛔ 不要依赖 cwd。
- ★ **只在这个目录加开发工具**：`../scripts/` 的边界是"运行时 / 发行内容"，新增取证脚本不要放回去。
