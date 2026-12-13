# AOT v13 S5 · 删对照物（五分类 / ⑤ / 64 / pd_cont_*）并重测 50/64/105 根

- id: REQ-01M9R2K8N6WDR7M2577GY3MGVA
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 做什么

删对照物：`@lift_shim_post` / `_slow` 五分类、⑤ 迭代与 64 上界、调用点的 `mode 0`、`pd_cont_*`、
`sp_resume`/`pd_cont_ok` 铸造 status 0。

## 判据

- `rg` 零命中 + 生成物里 `%st` 不在调用点出现；
- 50 / 64 / **105** 根如实重测（105 现在红：host WRITE fault `0x08800000`；重测后若仍红，另开缺陷单）；
- 20 根 ON/OFF 的墙钟 A/B（≥3 对、中位数、只用量有界的 run）——**只作归因**，⛔ 不当收口判据。

## 已知前置（扩壳前必须处理）

- `take_control && eip == ret_ea ⇒ Normal` 的 esp 口径（见 S4 的"前置"）；
- `status 3` 现在仍翻成 `HANDOFF`（临时沿用旧 `pd_sp_esc_`，是 S1 的显式偏离）⇒ 改成"立即 `@seh_pump`"是 S5 的动作；
- 为 `shim-shell` 造一条**常驻**守卫（会红）是可选项：ON 构建的 26 根不在默认门禁里，今天用 S1 节点的
  `done_reason`（含对抗实验读数）当凭据。

## 迁移清单的全局性（S5 必须显式决定）

迁移清单是**全局**的（`gen/lift_iat.h` 的构建期常量）。S5 清空清单改"全量槽"时，必须**逐槽显式决定**，
⛔ 不许把"清单空了"当成"全迁完了"——那会让未迁移的槽静默退回旧路径而没人知道。
