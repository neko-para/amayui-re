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

## S4a 的实测约束（2026-12-14，父级确认）

要让"同步回调"这条路有**执行读数**，回调 EA 必须在 D-ABI 集合里：`DispatchMessageA → WndProc` 的回调入口
**`0x004B92F0`**（闭包里已有，`why: indirect-entry`）。S4a 的读数用 `-DLIFT_AOT_PROTO_DABI=0x004B92F0`
与根文件**取并集**（并集是 P3.5 既有行为，不是新开关）。

- **不带并集**的 ON 构建 + 任何有输入的 run ⇒ 第一次 `DispatchMessageA` 会**响亮停并点名该 EA**（设计如此，
  ⛔ 不许静默退回 resume 风格）。OFF 路径不受影响。
- 读数（S4a）：SAVE10 具名路由 `sync-call=42 sync-call-ok=42 sync-call-stop=0`，`续延 111→69`
  （差额正好 42 = 不再走 resume 的次数）；boot-240 无输入 ⇒ `sync-call=0`（不派发消息）。
- ⇒ **这条单的判据要求"闭包/选择集里包含回调 EA"**；能不能自动预收（而不是靠 `-D` 并集）就是下面要回答的问题。
