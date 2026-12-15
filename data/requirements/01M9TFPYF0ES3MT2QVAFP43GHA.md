# D-ABI 回调 EA 的入口面：WndProc / 0x45EAC0 已恢复；不在根集的回调 EA 待用户澄清

- id: REQ-01M9TFPYF0ES3MT2QVAFP43GHA
- type: req
- status: open
- parent: REQ-01M7JHSEKXW8KAKB6K2RS645M7
- tags: [emulator-lift, aot, callback]

> **2026-12-16 更新**：S4b 已恢复 WndProc 家族（`0x4B92F0`），U1 已恢复 `0x45EAC0`（`3e2f3ef7`）；两者现在都是 D 入口（`@lookup_entry` kind 0）。本单剩「不在 closure 根集的回调 EA（`0x43BEA0`/`0x4D5E40`/`0x4F80E0`/`0x47A1B0` 等）扩根/选中集」一项，用户 2026-12-15 表示尚不清楚、暂不裁决。以下旧审计保留为历史。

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

## 进展（2026-12-14 · A 已落 `c337331a`）

- 设计：`.tmp/cjmp/design.md`（Q1：`computed jump` 不是静态判据，是 D 体发射器 `fail()` 被探针档成 skip；74 根 = 8 跳表 + 2 `jmp reg` + 64 `jmp [mem]`）。
- **A（D 体间接 `jmp` → 动态 HANDOFF）** 已落：`lift_gen_emit.cpp` 的 `emitTerminator` 间接 jmp 分支改成 `readValue(op)` → `emitProtoHandoff(target, HandoffKind::Dyn)`；
  守卫 `tools/test/dabi-jmp-handoff.test.mjs`（改回 fail ⇒ 红）。**ON 全闭包**：`specialized=797 skipped=535 of 1332`（旧 714/618）；
  skip 直方图 `computed 74 → 0`；`table lookups 1,749,554 → 1,749,827`；oracle green。
  74 个 computed 根中 72 个转 specialized；**2 个仍 skip**：`0x4B92F0` ⇒ `S5: call site 0x4B9373`（`call PostMessageA`），
  `0x418CC0` ⇒ `S5/B: guest-call resume 0x418E00 ... not a dispatchable entry`（`call __CxxThrowException@8`）。
- **未做 / 下一步**：**B**（D 体跳表 devirt / local switch；`jmptab_devirt` 命中且 case 全 local 时发 `switch`，需补 `buildSsaGraph`/`preds_`/`noteGuestEdge`）；
  **C**（WndProc 的 S5 call 站点迁移：至少 `0x4B9373 PostMessageA`；`timeGetTime` 在快速路径排除清单里 —— 需裁决；`DefWindowProcA` 等）。
  只有 B+C 都做了，`0x4B92F0` 才重新成为 D-ABI 入口（`@lookup_entry(0x4B92F0).kind == 0`），S4a 同步路径与 12 处回调迁移才可能解锁。

## 进展（2026-12-14 · B 已落 `bb8de21a`）

- **B**：D 体 `jmptab_devirt` 命中且 case 全 local ⇒ 发函数内 `switch i32 target`（case → `bb_<item>`；default 块 → 动态 HANDOFF）；
  新增 `FnEmit::protoDevirtCases`、`buildSsaGraph` 补 case 边；未命中仍走 A 的动态 HANDOFF。守卫 `tools/test/dabi-jmp-handoff.test.mjs` 5/5（两条变异实测红）。
- ON 全闭包：`specialized=797 skipped=535`（与 A 相同）、`oracle=green`；D 体 switch **2 站点 / 2 函数 / 5 case**（`@g_4E4BF0_s`、`@g_4E78E0_s`）；
  `table lookups` 1,749,827 → 1,750,948（同二进制重跑 1,750,616，**高负载下计数有抖动**，未归因）。
- **仍未解锁**：`0x4B92F0` 被 `S5: call site 0x4B9373`（`call PostMessageA`）skip；`0x418CC0` 被 `S5/B resume`（`call __CxxThrowException@8`）skip。
  下一步 **C**：wndproc 的 S5 call 站点迁移（`PostMessageA` / 后续 `DefWindowProcA` / `KillTimer` / `GetForegroundWindow` / `timeGetTime`；
  `timeGetTime` 在快速路径排除清单里 ⇒ 政策裁决），另 `0x418CC0` 的 S5/B resume。

## 进展（2026-12-15 · C1 30 槽 + split=8 修好）

- 先决：split=8 全闭包已修（`REQ-01M9SCS8AKZ550C33N1R0FNG90` done，`ead92f79`）；C1 = 30 个安全 shim 槽入 `shimShellMigrated`（`31517791`）：`specialized=807 skipped=525`（797/535 → 807/525），S5 skip 101→91；ON split=8 与 split=1 define 集合相同。
- `0x4B92F0` 仍 skip（`0x4B967B call DestroyWindow`；其后 `0x4B9689 ShowWindow`）——这两个是 `kTakeControlImports` 回调生产者，⛔ 不能入壳，要走 S4b 同步调用；`0x4B99B7` 仍 skip（`0x4B9A17 call SendMessageA`）。
- `0x4B92F0` 分量内还有 4 个 `call [非 IAT 绝对地址]`（`0x4B9A2E/0x4B9A6D/0x4B9AE1/0x4B9F60`；槽 0x55E1B8/E1D0/E1CC）撞 `emitProtoCall` 的 `absoluteSlotEa` 判据——设计复审的 C2（改成 `absoluteSlotEa && import_slots.count(slot)`），未实现；拆开要等 S4b 一起才可观察。
- 下一步：① 回调生产者（`DestroyWindow`/`ShowWindow`/`SendMessageA` 等）迁同步调用；② 非 IAT 绝对 call 的发射器判据（C2）；③ 其它回调 EA（`0x45EAC0` fs/gs 等）。⇒ `REQ-01M9SD822…` 仍 blocked 在本单。
- 工作稿：`docs/03-emulator/v13/wndproc/` 与 `docs/03-emulator/v13/split8/`。

## 进展（2026-12-15 · S4b WndProc 家族 + C2 + 6 槽）

- `fbf75de9` C2：`call [mem]` 的静态解析只认 `import_slots`（非 IAT 绝对 call 走动态 HANDOFF）。
- `429cd2ca` S4b：CreateWindowExA/DestroyWindow/ShowWindow/UpdateWindow/SendMessageA 迁 `callGuestSync`（OFF/结构不可用保留 `startWndProc`+`finishShim`；取得哨兵后 `Unavailable` 响亮停）；6 个 WndProc 家族槽入 `shimShellMigrated`（42→48）。
- 读数（1,332 根 / ON / split=8）：`specialized=811 skipped=521`（807/525→811/521；`0x4B92F0`/`0x4B99B7`/`0x4BA310` 不再 skip，另解锁 `0x4EE154`）；`@lookup_entry` 命中 `le_hit_4B92F0`（kind 0）；`max-part=20,461,026 B`（余量 510,494 B）；boot-240 指纹不变（`sync-call=2/2/0`）；SAVE10 `sync-call=44/44/0`、`survived`。
- 仍未解决：`0x45EAC0`（字体）fs/gs skip；`0x43BEA0`/`0x4D5E40`/`0x4F80E0`/`0x47A1B0` 等回调 EA 不在 closure 根集（已是派发表 U 分量；扩根/选中集待裁决）。下一步 U1 fs/gs（`REQ-01M9V0F5MZC2J9DAV6H2BKMY1K`，被 split 预算单 `REQ-01M9V0EQNKQK90HRYVGVRX171T` 阻塞）→ U2 font → U3 根/选中 + locale。

- **用户 2026-12-15**："回调 EA 扩根/扩选中集"这个问题**尚不清楚** ⇒ 暂不裁决；在用户明确之前不要把扩根/选中集当已定路线（可先准备解释/取证，但不实施）。
