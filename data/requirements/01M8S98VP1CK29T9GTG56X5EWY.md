# 🐞S3 插件设置的 schema default 与代码 fallback 是两份真源（设置页显示 10、插件实际 5）

- id: REQ-01M8S98VP1CK29T9GTG56X5EWY
- type: bug
- status: done
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- verify: apps/emulator-lift/tests/plugin_runtime.cpp#plugin/settings-default
- repro: apps/emulator-lift/scripts/plugins/field-point-visible.ts#settingsFor
- severity: S3
- tags: [emulator-lift, plugin, settings]

## 一句话

插件自报的 schema 里写了一份 `default`，而插件代码读值时又传了一份 fallback（`boolSetting(ctx, domain, "x", false)`）——
**同一个缺省值有两份真源**，可以静默漂：设置页显示 `10`，插件实际用 `5`。修后缺省只保留声明侧一份：
读点用 `settingDefault(SETTINGS_SPEC, key, fallback)` 从同一份 `registerPlugin({ settings })` 声明取。

## 证据（2026-12-02；2026-12-03 声明式 schema 落地后更新）

- 声明侧：`apps/emulator-lift/scripts/plugins/field-point-visible.ts` 的模块级 `SETTINGS_SPEC`
  （`on` / `diag` 的 `default: false`）随 `registerPlugin({ settings: SETTINGS_SPEC })` 交给宿主；
  宿主在装载期归一，`initFromFiles` 后写保留域 `settings.schema`（C1a）。
- 读取侧：同文件 `settingsFor()` 的 `boolSetting(..., settingDefault(SETTINGS_SPEC, key, false), …)`。
- 全仓生产读点仍只有这一个插件；今天两侧恰好一致，所以这是潜伏 S3（零可见症状）。
- 出处：`docs/03-emulator/settings-model.md` §②Q2-③。
- 历史：修前写侧是 `registerSettings` + `buildSchema`（`lib/settings.ts`），C1a 已把这份 JS 归一删掉，
  改由宿主 C++ 归一；本单的修法因此改成"读点引用同一个模块常量"，不再依赖已被删除的函数。

## 修法（已落地）

`lib/settings.ts` 新增纯函数 `settingDefault(spec, key, fallback)`：没登记 / 没给 `default` / 类型不匹配 ⇒ fallback，
永不抛错；`field-point-visible.ts` 的两个读点改用它。设置页仍只读盘上的 `settings.schema`，两侧同源。

## 判据

- **运行时**：夹具 `settings-default.js` 的 schema `default: 10 / true`、读点 tripwire `5 / false`；
  修前红（`5 != 10`、`false != true`），修后 `plugin/settings-default` 绿。
- **生产形状**：`plugin-field-switch` 的 `field-switch/static-contract` 要求 `settingDefault(` 出现、
  且 `boolSetting(ctx, domain, "on", false` / `"diag", false` 不再出现；回退生产读点 ⇒ 该条红。
- 变异：`tools/mutate-check.mjs` 的"读点又嵌了一份字面缺省" ⇒ `plugin-field-switch` 红。

## 未做

- 没有把 schema 变成宿主强校验（会破坏未知 key 的前向兼容）。
- 没有扩 schema 类型（仍只有 bool / number）。
