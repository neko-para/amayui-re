# `adv-index/TEST01.BIN.json` —— `plugin-patch-index` 的测试夹具逐脚本索引（手写）

> 本文件是 `apps/emulator-lift/tests/plugin_fixtures/adv-index/TEST01.BIN.json` 的说明书。
> ⛔ 不是索引 schema 的真源：真源是 `pnpm tools adv-overlay-index describe`；
> 本夹具手写 **2 页 / 3 site**：第 0 页有日文 + 振假名 + 2 个 site（schema v2 的 `tokens` =
> text / ruby / text，**按行序**），第 1 页只有 1 个 site（`japanese: []` / `tokens: []` 的"空页"形态），
> 用来判 `group()` 的空数组与 `lookup()` 的 page/group 对齐。

## 怎么查

```bash
pnpm tools adv-overlay-index describe   # 字段 / 不变量 / 失败模式（唯一真源）
node -e "const d=require('./apps/emulator-lift/tests/plugin_fixtures/adv-index/TEST01.BIN.json'); console.log(d.pages, d.siteToGroup)"
```

## 怎么改

- 只在**需要覆盖新的字段形状 / 失败模式**时改；同步改
  `apps/emulator-lift/tests/plugin_patch_index.cpp`（以及 `plugin-runtime` 的
  `tests/plugin_fixtures/patch-api.js`）。
- 保持 `pages[].id == 数组下标`、`siteToGroup` 与 `pages[].sites` 一一对应（索引的硬不变量）。
- `tokens` 是 v2 起的主字段（v3 加 `kind:"line"`）：`japanese` / `furigana` 是它的兼容投影（分别为
  `kind:"text"` / `kind:"ruby"` 的序列），改一处要同步另一处。`font` 是 v3 的字体元数据（页级 / script 级）。
- ⛔ 不要用真实 `dist/adv-overlay/**` 覆盖：pure 档 CTest 不依赖安装树 / 生成物。
