# `apps/emulator-lift/scripts/` —— **运行时 / 发行内容**

本目录只放宿主在运行时读取的脚本（发行包带走 `plugins/` 与 `ui/`；`tsconfig.json` 只是类型配置）：

| 落点 | 是什么 |
|---|---|
| [`plugins/`](plugins/README.md) | 插件运行时：`plugin.d.ts` 合同、发行插件、`lib/` 库、`routes/` 入口（含**测试驱动**，⛔ 不随发行）、`examples/` 类型示例（不参与构建） |
| [`ui/`](ui/README.md) | HUD / 设置页等 UI 脚本；保留 id `hud` 的开发回退根 |
| [`tsconfig.json`](tsconfig.json) | `pnpm typecheck` 用的类型配置（**配置，不是发行脚本**） |

- ★ **开发工具不在这里**：取证 / 构建后分析 / 清理 appdata 的脚本在 [`../tools/`](../tools/README.md)
  （`analysis/`、`win/extract-icon.mjs`、`reign-move-profile.mjs`、`clean-appdata.sh`）——它们不进发行包。
- ★ **插件根边界 = `plugins/`**：`LIFT_PLUGIN_DIR` 指这里；相对 import 只允许落在该根内
  （`routes/` 的入口用 `../lib/…` 向上，允许；越出根仍拒）。⇒ ⛔ 不要为了整理目录把运行期文件搬出
  `plugins/`，除非同时改 loader 的根边界、CMake 注入与 CTest 路径。
- ★ **`recipes/` 已删除**：`.plan` / `--input-plan` 于 2026-11-27 整体退役（见
  [`docs/03-emulator/input-plan.md`](../../../docs/03-emulator/input-plan.md)）；⛔ 不要在这里重建占位目录。
- ★ **`routes/` 里的 `quit-at-title.ts` / `scenario-*.ts` 是测试驱动**（CTest / 复现），不是发行插件；
  分类以 [`plugins/README.md`](plugins/README.md) 的「目录里哪些是发行内容」为准。
