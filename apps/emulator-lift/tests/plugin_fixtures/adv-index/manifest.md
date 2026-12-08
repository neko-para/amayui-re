# `adv-index/manifest.json` —— `plugin-patch-index` 的测试夹具清单（手写，不是生成物）

> 本文件是 `apps/emulator-lift/tests/plugin_fixtures/adv-index/manifest.json` 的说明书。
> ⛔ 不是索引 schema 的真源：真源是 `pnpm tools adv-overlay-index describe`（`tools/adv-overlay-index.md`）；
> 这里只是**手写的 1 脚本 / 2 页 / 4 site / 2 个 line token**夹具（`schemaVersion: 3`；每页带 `tokens`（含 `line`）与 `font`），
> 供 `plugin-patch-index` 与 `plugin/patch-api` 用。

## 怎么查

```bash
# 真实索引的字段 / 不变量 / 失败模式（唯一真源）
pnpm tools adv-overlay-index describe

# 本夹具的读数（1 个脚本、2 个 group、4 个 site、2 个 line token）
node -e "const m=require('./apps/emulator-lift/tests/plugin_fixtures/adv-index/manifest.json'); console.log(m.scripts, m.totals)"
```

## 怎么改

- 只在**需要覆盖新的失败模式**时改（例如加一支脚本 / 改 `mismatches`）；同步改
  `apps/emulator-lift/tests/plugin_patch_index.cpp` 里的判据。
- ⛔ 不要拿真实 `dist/adv-overlay/**` 覆盖它：那会让 pure 档 CTest 依赖安装树 / 生成物。
- 字段形状与真实生成的 `manifest.json` 相同；`describe` 是字段语义的唯一来路。
