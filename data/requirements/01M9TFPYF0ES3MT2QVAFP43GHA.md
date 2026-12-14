# D-ABI 回调 EA 的入口面：不切碎后 WndProc 0x4B92F0 变 skip（computed jump），其它回调 EA 不在 root 集

- id: REQ-01M9TFPYF0ES3MT2QVAFP43GHA
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- tags: [emulator-lift, aot, callback]

## 收什么

把「回调 EA 能不能作为 D-ABI 入口」这件事查清并给落点：`@lift_call_guest_sync` 的入口判据是
`@lookup_entry(callee).kind == 0`（callee 必须是 D-ABI 选择集里的 root）；不切碎后，多个回调 EA 不再是 D 入口：

- **`0x4B92F0`（WndProc）**：旧 closure 下是 root + **specialized**（S4a 的 `DispatchMessageA → WndProc` 同步调用靠它）；
  新 closure（1,332 根）下它是 root 但 **skip**：`computed jump is out of scope @ 0x4B9338`（`.tmp/v13-onmac/on-unsplit.build.log`）
  ⇒ 同步调用在入口判据**响亮停**。
- **`0x45EAC0`（字体回调）**：root 但 `fs:/gs @ 0x45EACA` skip（旧新都一样）。
- **DDraw `0x43BEA0` / winmm `0x4D5E40` / locale `0x4F80E0` / mesh `0x47A1B0` 等**：**旧新都不在 closure 根集**（grep 0）⇒
  `@lookup_entry` 直接 miss。

⇒ 审计 `REQ-01M9SD822EK0PFE2X08YWET57S` 的结论：**现在能新增迁移 0/12 处**（`.tmp/cb-migration/plan.md`）。

## 可选路线（需要裁决，长程期间不拍板）

1. **D-ABI 支持 computed jump / 跳表**（把 0x4B9338 这类纳入 D 体）⇒ 恢复 0x4B92F0 及 79 个同类根的 D 体资格；
2. **D-ABI 入口面与 closure root 解耦**（回调 EA 作为额外 D 入口）——⚠ 与用户裁决"不要多入口 D 体"冲突，需先问；
3. 接受"带 computed jump / 不在根集的回调 = 非 D 入口" ⇒ v13 的同步回调（`REQ-01M9R2KAWEN3VTFCGQVV3RPWQZ` 的 (a) 裁决）前提被推翻，要重审；
4. 旧 closure（切碎）恢复？——与用户裁决"不切碎"冲突。

## 判据

先定路线（需用户裁决）；定了之后：至少一个回调 EA 成为 D 入口 + `@lift_call_guest_sync` 不响亮停 + 指纹不变；
或路线 3：明确改 v13 的 K3 裁决并把同步回调路径标成"只在特定选择集可用"。

## 未做

- 未验证 SAVE10 在新 closure + 并集 `0x4B92F0` 下的读数（推断是 `sync-call=1 ok=0 stop=1`）。
- 未查 D-ABI 是否已有 computed jump 的支持点（`lift_gen_emit.cpp` 的 computed jump 是 fail 还是 skip）。
