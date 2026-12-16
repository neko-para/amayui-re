# C2-x87 · D 体 x87 覆盖（HostCtx.cpu 派生 %cpu + 复用既有发射器）

- id: REQ-01M9YK0VD53B74N36HS7W5HZZM
- type: req
- status: doing
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- tags: [emulator-lift, aot, coverage, x87]

## 收什么

把 D 体对 x87 的生成期拒绝（`protoDabiNeedsCpuReason` 的 `opIsX87 → "x87"`）改为通用能力：含 x87 的 D body 在入口从 `%host → HostCtx.cpu → X86` 派生本地 `%cpu`，复用 U 体既有的 x87 发射器与 `void @lift_x87_sem(ptr %cpu, i32)`。不改 9 槽 live-in/out、40 B canonical、helper 签名、SEH/停机路径；不按 EA 特判。

## 现状（T0，2026-12-16）

- 全分量 skip 原因 x87 = 560；1,332 闭包根 = 170（闭包根最大类；S5=561 比 x87=560 多 1）。
- 状态权威面是 `X86.fpu`（经 `HostCtx.cpu`），不是 `HostCtx.state.f`；x87 不在 9 槽里。U1 的 fs/gs 已有同一 `%host → HostCtx.cpu` 先例。
- 设计分析（只读工作稿）：`.tmp/v13-c2/x87-analysis.md`。解除门后 x87 拒因桶应归零，但总 skip 下降量需重探（第二拒因/固定点翻转；T0 已见 11 行翻转）。

## 判据

- 探针：`x87` 原因桶归零、`eligible+skipped==requested`、每个此前 x87 root 要么 eligible 要么带非 x87 原因（无行消失）；总 skip 变化写报告，不写死数字。
- 新增 `tools/test/dabi-x87.test.mjs`（源码形状：x87 门已放行、D prelude 从 `offsetof(HostCtx,cpu)` 派生 `%cpu`、helper 仍收 X86 指针、无第二套 x87 门）与 CTest `proto-x87-lifted` 合成夹具（`HostCtx.state.f` 放陈旧哨兵、活值在 `cpu.fpu`；含 inline 与 helper root）；两者改动前红、改动后绿。
- 具名回归：`node --test tools/test/dabi-fsgs.test.mjs`（同步其 `return "x87"` 定位锚）、`ctest -R '^(proto-x87-lifted|proto-fsgs-lifted|proto-dabi)$'`。真实 ON 生成后 `--verify-split`/max-part，超 22 MiB 停下交用户。
- 诊断保留；不加 mutation 条目（读数/诊断类；源码守卫与夹具已覆盖静默失效）。

## 边界 / 不做

- 不依赖 promotion/C1b/C3。不动 `aot/closure.txt`、4 个 U 例外、回调选择面、`--proto-dabi*`、helper ABI、9 槽/268 B canonical。
- 未覆盖：`Fild/Fist/Fistp` 非 16/32/64 位宽度仍由 `unsupportedReasonOf` 保留拒绝；`Packed`/`Sse` 仍拒；未登记 x87 op 仍走 `emitTrap`。
