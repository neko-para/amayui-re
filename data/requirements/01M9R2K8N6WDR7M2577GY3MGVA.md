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
