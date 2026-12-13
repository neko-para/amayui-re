# AOT · 调用点 v13：shim = 真调用（删掉 @lift_shim_post 五分类与 64 步上界）

- id: REQ-01M9R2K0TRR800XA2K0HMDYM10
- type: req
- status: open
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

## 判据（收口）

1. S1–S5（子单）全部 done；
2. `rg 'lift_shim_post|pd_cont_|sp_over'` 在发射器里零命中（对照物已删）；
3. 26 根指纹：`exit 0` / `stopped @ 00498AE4` / arena `108595152/108595152/21` / frames 240；
4. OFF 默认档 `out/aot` 对 `p2a/offgen2` **12/12** SHA-256 全等；
5. 调用点的 IR 里**不出现 `%st`**（`%st` ABI = 0 的静态读数）。

## 已完成（stopgap，⛔ 不是"机制已修"）

- `f802baeb`：`pd_cont_ok` 收口前写 eip + `protoStepOnce` 推进 `cpu.eip`；**整套删掉 `--proto-dabi-cont` 开关**；
- `911a158a`：⑤ 的 64 步耗尽改 `HANDOFF %sp_cur`（50 / 48 / 49 / 64 根绿），加计数 `shim-bound`。

## 不在本单

- 全闭包 `fault 0x54`、105 根的 host WRITE fault `0x08800000`：D-ABI 的**状态/边界**缺陷，归"语义与覆盖"侧；
  §13 落地后重测再定（载体在换）。
- `timeGetTime` / `PeekMessageA` 的快速路径（`clock_fast` / `peek_fast`）：迁移时**必须保持**计数不变，
  ⛔ 不许在任何一步里"顺手改成通用路径"。
