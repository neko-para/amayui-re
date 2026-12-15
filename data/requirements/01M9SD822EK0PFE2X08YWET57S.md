# S4 遗留 · 宿主→guest 回调旧路生产者迁移（12 处）到 @lift_call_guest_sync（⑥b 的前置）

- id: REQ-01M9SD822EK0PFE2X08YWET57S
- type: req
- status: blocked
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- blocked_by: [REQ-01M9TFPYF0ES3MT2QVAFP43GHA]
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

## 审计结果（2026-12-14，`.tmp/cb-migration/plan.md`）

**现在能新增迁移 0/12 处**：每一处的实际回调 EA 都**不是**新 closure 的 D-ABI specialized 入口
（`0x4B92F0` WndProc 现为 skip `computed jump @ 0x4B9338`；`0x45EAC0` 字体 `fs:/gs @ 0x45EACA`；
DDraw `0x43BEA0` / winmm `0x4D5E40` / locale `0x4F80E0` / mesh `0x47A1B0` 等**旧新都不在 closure 根集**）。
⇒ 本单被 **`REQ-01M9TFPYF0ES3MT2QVAFP43GHA`**（D-ABI 回调 EA 的入口面）阻塞。
最严重：新 closure 让 WndProc `0x4B92F0` 变 skip ⇒ **S4a 已迁移的 `DispatchMessageA → WndProc` 同步路径首次调用会响亮停**
（`@lift_proto_sync_not_dabi`）；新 closure 下并集 `--proto-dabi 0x4B92F0` 也无效（skip 判据先于选择）。
具名路由：boot-240 触发 `CreateWindowExA/WM_CREATE`、`ShowWindow/WM_SIZE`、字体回调；SAVE10 触发 `DispatchMessageA`、
`EnumSystemLocalesA`、dshow；DDraw/mesh/winmm 无现成路由。
另：需求正文 ①–⑦ 只数到 11，审计表 12 行多出的第 12 行为 `DispatchMessageA` 的旧路兜底（`user32_window.cpp:947`）。

## 进展（2026-12-15 · WndProc 家族 5 处迁完）

- `429cd2ca`：WndProc 的 5 个旧路入口（CreateWindowExA/DestroyWindow/ShowWindow/UpdateWindow/SendMessageA）迁 `callGuestSync`（OFF/结构不可用保留旧路）；WndProc 家族 6 槽入 `shimShellMigrated`（42→48）。
- 读数：1,332 根 ON split=8 `specialized=811 skipped=521`；`0x4B92F0`/`0x4B99B7`/`0x4BA310` 不再 skip；boot-240 `sync-call=2/2/0`、SAVE10 `sync-call=44/44/0`、无 `[sync-call] ⛔`、指纹不变。
- 剩余：DispatchMessageA 的 OFF 兜底（等 resume 退役）、字体（`0x45EAC0` fs/gs）、DDraw、dshow、mesh、winmm、`EnumSystemLocalesA`（入口面/扩根见 `REQ-01M9TFPYF0ES3MT2QVAFP43GHA`）；本单仍 blocked。工作稿：`docs/03-emulator/v13/s4b/`。

## 进展（2026-12-16 · U1 解锁 font）

- U1 fs/gs 已落（`3e2f3ef7`，`REQ-01M9V0F5MZC2J9DAV6H2BKMY1K` done）：`0x45EAC0` 成为 D 入口（kind 0）；font 的 `EnumFontFamiliesExA` 同步迁移（U2）已解阻、为下一单元。其余生产者仍受回调 EA 入口面/扩根（用户 2026-12-15 未裁）所阻；本单仍 blocked。

## 进展（2026-12-16 · U2 font 完成）

- U2 font 同步已落（`cc196e82`，`REQ-01M9XA3KMC66B6TG4GBM2S1SGJ` done）：`EnumFontFamiliesExA` 取得哨兵后宿主循环 `callGuestSync`；ON boot-240 `sync-call=18/18/0`、SAVE10 `60/60/0`，指纹不变；OFF fallback `gdi` 仍绿。
- 剩余：DispatchMessageA 的 OFF 兜底（等 resume 退役）、DDraw、dshow、mesh、winmm、`EnumSystemLocalesA`；本单仍 blocked（入口面/扩根用户 2026-12-15 未裁）。工作稿：`docs/03-emulator/v13/u2-font/`。
