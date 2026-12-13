# AOT v13 待核 · take_control 的 9 个站点归到 ShimOutcome 四档

- id: REQ-01M9R2K9CKW9R92QBB0TPD9MR6
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 待核

`take_control` 的 9 个站点（含 `RaiseException` / `RtlUnwind`，今天靠 `gen/lift_iat.cpp` 的 10 条手写名单兜）
能不能都归到 `ShimOutcome` 的四档：`Normal / Redirect / Stop / Seh`。

## 判据

逐个站点给出归属与证据；归不进去的 ⇒ 先补 `ShimOutcome` 字段，⛔ 不许留在薄壳里靠比较 `cpu.eip` 反推。
