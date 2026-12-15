# AOT · 调用点 v13：shim = 真调用（删掉 @lift_shim_post 五分类与 64 步上界）

- id: REQ-01M9R2K0TRR800XA2K0HMDYM10
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ

## 收什么

把 D-ABI 的**调用点**从"trampoline 风格（交回 next EA + 五分类迭代）"改成**真调用**：

- shim 调用 = `%ShimOut` 薄壳（guest-ABI 适配）+ 在**构建期已知**的 `%bb_<resume>` 继续；
- 回调 = `@lift_call_guest_sync` 的**同步调用**（一等能力，不是回退）；
- 跨分量 `jmp` = `HANDOFF`（可选 `musttail`）。

设计真源：`docs/03-emulator/aot-function-abi-design.md` **§13**（含 2026-12-14 复审后的 4 条 P0 修正）。

## 为什么

- 根因读数：`pd_cont_ok` 缺 `canonical.eip`（已修 `f802baeb`）暴露"`next == %ret_ea` ⇒ 我这一帧返回了"
  这条**推断不成立**（它只说明控制到了那个 EA，不说明返回地址被 pop）；
- `@lift_shim_post` 的 64 步预算被"20 条记录 × 3 个组件跳"的真表遍历顶穿（第 50 根红）；
  它不是环，是预算太小的**症状**；
- 用户裁决（2026-12-14）：shim 与 guest 调用同构，只多一层 guest-ABI 适配；
  "迭代帧 + 上界"不该存在；**只有停机 / 异常 / 回调没有正常返回**才回退。

## 判据（收口）与现状（2026-12-14 · macOS arm64 · HEAD `ba00ca4c`）

| # | 判据 | 现状 |
|---|---|---|
| 1 | S1–S5 全部 done | ✅ S1/S2/S3/S4/S5 全 done（S3b 已 dropped：0 个可测站点、阻塞在独立的 x87/SSE 禁令；⑥b 的前置已单列） |
| 2 | 发射器里 `lift_shim_post|pd_cont_|sp_over` 零命中 | ✅ `rg` 在 `src/` 全树 = **0** |
| 3 | 26 根指纹 | ✅ ON 26/50/105 根**全绿**：`stop_ea=00498AE4` / `frames=240` / arena `108595152/108595152/21` / `misses=0`；`specialized` = 24/2 · 45/5 · 79/26（与 win32 逐档相同） |
| 4 | OFF 默认档 12/12 SHA-256 | ⚠ 本设备无 `.tmp/radical-aot/p2a/offgen2` 基线 ⇒ **替代判据**：ON 前后 `out/aot/*` **27/27 逐字节相同** + cache 两个 DABI 键为空；win32 侧记录为 12/12 |
| 5 | 调用点 IR 不出现 `%st` | ✅ `%st` 静态读数：`d_body` 79 函数全部落在**边界**类别（`exit_commit` 1199 / `handoff` 1430 / `host_boundary_shim` 153 / `rep_region` 24+18+6 / `d2d_exit` 30 / `shim_shell_exit` 17）；**`non_boundary=0`、`guest_call_site=0`、`closed=yes`** |

其他读数：SAVE10（105 根 **+ 并集 `0x004B92F0`**）`sync-call=42 ok=42 stop=0`、续延 69；裸 105 根（不带并集）按设计**响亮停并点名**该 EA。

## 仍未收口的一件事（所以本单还开着）

子单 `REQ-01M9SD822EK0PFE2X08YWET57S`「宿主→guest 回调旧路生产者迁移（12 处）」= S4 的 **⑥b** 的退役前提。
设计 §13.3.4 写死"退役前提 = 全部回调走同步调用"：WndProc 5 处已迁（S4b）；font 的 U1 前置已解（U2 下一单元）；DispatchMessageA 只余 OFF 兜底；
DDraw/dshow/mesh/winmm/EnumSystemLocalesA 仍受回调 EA 入口面/扩根所阻（用户 2026-12-15 未裁决）。
⇒ `kContinuationEa` 的"下一个该跑谁"语义与 `GuestCallStack::start/resume` **今天不能删**；本单保持 doing。

## 已完成（stopgap，⛔ 不是"机制已修"）

- `f802baeb`：`pd_cont_ok` 收口前写 eip + `protoStepOnce` 推进 `cpu.eip`；**整套删掉 `--proto-dabi-cont` 开关**；
- `911a158a`：⑤ 的 64 步耗尽改 `HANDOFF %sp_cur`（50 / 48 / 49 / 64 根绿），加计数 `shim-bound`。

## 不在本单

- 全闭包 `fault 0x54`、105 根的 host WRITE fault `0x08800000`：D-ABI 的**状态/边界**缺陷，归"语义与覆盖"侧；
  §13 落地后重测再定（载体在换）。**已重测**：全闭包 M1/M2 绿、M3 崩（`fault ea 0x0000055B`）——
  见 `REQ-01M9SFTCFTD7TTQQNJTBSMFPAT`。
- `timeGetTime` / `PeekMessageA` 的快速路径（`clock_fast` / `peek_fast`）：迁移时**必须保持**计数不变，
  ⛔ 不许在任何一步里"顺手改成通用路径"。

## 收尾（2026-12-14，macOS arm64）

- 之后落地的提交：`320ea479`（rep 9 槽）/ `ad3934f7`（根块 phi）/ `8b1723a3`（**D→U 真调用** `@lift_call_guest`）/
  `c9ba7df5` `fdf31d03` `74b4b3bb`（D 体跨分量尾转 S1–S3 + 环闸口）/ `d34466ea` `ca712329`（闭包不切碎 3,376→1,332 根）/
  `c337331a` `bb8de21a`（D-ABI computed jump：动态 HANDOFF + 跳表 devirt）/ `52891013` `556409eb`（门禁红修绿）。
- 现状：闭包 1,332 根；D-ABI 全闭包 `specialized=797 skipped=535 of 1332`；ON boot-240 指纹绿；
  `table lookups` 1,749,554（不切碎）→ 1,750,948（B 后，噪声）；OFF 单跑 1,832,237。墙钟 A/B 无结论（高负载）。
- 仍未收口：`REQ-01M9SD822EK0PFE2X08YWET57S`（12 处回调迁移）**blocked** ← `REQ-01M9TFPYF0ES3MT2QVAFP43GHA`
  （回调 EA 的 D-ABI 入口面：`0x4B92F0` 现被 `S5: call PostMessageA @0x4B9373` skip；`0x418CC0` S5/B resume；`0x45EAC0` fs/gs）。
- 未决：D-ABI 默认开 / gate `9edc7aef` 去留；A/B 静默重测；工作稿入库 `docs/03-emulator/v13/`。

## 进展（2026-12-16）

- U1 fs/gs done（`3e2f3ef7`）：ON split=8 `specialized=1003 skipped=329`；`0x45EAC0` 成为 D 入口（kind 0）；`max-part=21,376,838 B` ⇒ 固定上限 22 MiB（split 仍 8）；boot-240/SAVE10 指纹不变。工作稿：`docs/03-emulator/v13/u1-fsgs/`。
- U2 font done（`cc196e82`，`REQ-01M9XA3KMC66B6TG4GBM2S1SGJ`）：`EnumFontFamiliesExA` 同步；boot-240 `sync-call=18/18/0`、SAVE10 `60/60/0`、指纹不变。工作稿：`docs/03-emulator/v13/u2-font/`。
- sync-SEH done（`62aa5dcc`）：sync 帧按 depth 保留整链到哨兵 / run reset；SEH 后回哨兵命名 Trap（用户裁决：SEH 仅退出路径、接受显式差异）；boot/SAVE 指纹不变。工作稿：`docs/03-emulator/v13/sync-seh/`。
- 用户 2026-12-16 裁：剩余回调 EA 按**目标形式**（全 D ABI；允许破坏性改动、包括中间不构建；不设计临时兼容/选择方案）推进；`REQ-01M9TFPYF0ES3MT2QVAFP43GHA` 已改写。cb-target 只读设计/复审（`.tmp/v13-cb-target`，待入库）建议全部分量 D 化；下一步按该目标态推进。
