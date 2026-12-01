# 🐞S3 插件设置的 schema default 与代码 fallback 是两份真源（设置页显示 10、插件实际 5）

- id: REQ-01M8S98VP1CK29T9GTG56X5EWY
- type: bug
- status: open
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- repro: apps/emulator-lift/scripts/plugins/lib/settings.ts#buildSchema
- severity: S3
- tags: [emulator-lift, plugin, settings]

## 一句话

插件自报的 schema 里写了一份 `default`，而插件代码读值时又传了一份 fallback（`intSetting(ctx,'x',5)`）——
**同一个缺省值有两份真源**，可以静默漂：设置页显示 `10`，插件实际用 `5`。现有模型里没有任何东西把这两处对齐。

## 证据（2026-12-02）

- 写入侧：`apps/emulator-lift/scripts/plugins/lib/settings.ts#buildSchema`（`default` 进 `settings.schema` 域的值树）。
- 读取侧：同文件 `intSetting` / `boolSetting`（缺省参数）、`configValue`（`ctx.config` → `ctx.params` → 默认）。
- 唯一的生产调用点：`scripts/plugins/field-point-visible.ts:393`（2 个 bool 项）—— 今天两者恰好一致，**没有任何判据保证它继续一致**。
- 评估出处：`docs/03-emulator/settings-model.md` §②Q2-③。

## 修法建议（未做）

`registerSettings` 把**归一后的 spec** 交回给调用方（返回值），读点从同一份 spec 取缺省值；或提供一个 `defaultOf(domain, key)` 的读口。
~20 行量级。⛔ 不要改成"宿主 set 期按 schema 强校验"（那会把 schema 变成权威，破坏未知 key 的前向兼容，见 `config.h:6`）。

## 判据

- 单点：给同一个 key 在 schema 里写 `default: 10`、代码里传 `5` ⇒ 必须能红（⛔ 不是断言"当前值是多少"）。
- 🚧 守卫待定：最省的是"读点只允许从 spec 取缺省"的静态检查（`rg` 级），或一个夹具插件在 smoke 里断言两者一致。
