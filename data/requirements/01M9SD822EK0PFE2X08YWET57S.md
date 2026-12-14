# S4 遗留 · 宿主→guest 回调旧路生产者迁移（12 处）到 @lift_call_guest_sync（⑥b 的前置）

- id: REQ-01M9SD822EK0PFE2X08YWET57S
- type: req
- status: open
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- tags: [emulator-lift, aot, callback]

## 收什么

把仍是 **resume 调度**（`kContinuationEa` = "下一个该跑谁"）的宿主→guest 回调生产者，逐个迁到
`@lift_call_guest_sync`（同步调用），迁完之后才能在 S4 的 **⑥b** 里退役
`kContinuationEa` 的语义与 `GuestCallStack::start/resume` 那套。

## 现状（2026-12-14 只读审计，`.tmp/v13-s4b/plan.md` Q3）

**12 处**旧路生产者：

1. WndProc 的 5 个旧路入口：`CreateWindowExA/WM_CREATE`、`DestroyWindow/WM_DESTROY`、
   `ShowWindow/WM_SIZE`、`UpdateWindow/WM_PAINT`、`SendMessageA/WndProc`；
   （`DispatchMessageA/WndProc` 已于 S4a `2287fe57` 迁到同步调用 —— 所以"唯一生产者"只在 shim 入口级成立）
2. 字体 `EnumFontFamiliesExA`（回调 `0x45EAC0`）—— 被 D-ABI 的 `fs:` 拒（`0x45EACA`），**先要解决那道禁令**；
3. DDraw；4. dshow；5. mesh（`IDirect3DXxx` 回调）；6. winmm 自有帧；7. `EnumSystemLocalesA`（自带状态机）。

## 判据（每迁一处）

- boot-240 与 SAVE10 的**指纹**不变（`exit` / `stop @ EA` / arena 三元组；⛔ SAVE10 不作 A/B）；
- `sync-call` 计数增加、该处的旧路入口在 `rg` 里归零；
- 该处触发得**真的走到**（今天多数在 boot-240 / SAVE10 里没触发 ⇒ 需要具名路由，否则只是"改完没验"）。

## 顺序（建议）

先做**有现成路由能触发**的（WndProc 的 5 个入口 = 任意一次开窗/关窗/重绘），再做 winmm / dshow / DDraw / mesh，
最后是字体那处（先解 `fs:`）。

## 未做

- 每处"在哪些 run 里真的走到"的取证（今天只有静态清单）；
- winmm 第二上下文的 `pumpSeh` 不读登记（它扫 `kContinuationEa`）—— 迁移时边界协议要同步改。
