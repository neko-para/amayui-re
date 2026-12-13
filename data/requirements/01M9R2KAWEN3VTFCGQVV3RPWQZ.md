# AOT v13 待核 · 回调入口 EA 的运行期判据（非 D-ABI 入口 ⇒ 响亮停）

- id: REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10

## 待核

回调入口 EA 的可得性：`WndProc` 是 guest 在 `RegisterClass` / `SetWindowLong` 里给的（**运行期**），
构建期不可枚举。

## 判据

- `@lift_call_guest_sync` 入口查 `@lookup_entry(%callee)` 的 kind；不是 D-ABI 入口 ⇒ **响亮停并点名 EA**
  （⛔ 不静默降级成"交回宿主续跑"）；
- 闭包的 call-closure 软根能否把这类 EA 预先收进来？收得进来 ⇒ 判据 = 在 boot-240 + SAVE10 上该停点 0 次触发。
