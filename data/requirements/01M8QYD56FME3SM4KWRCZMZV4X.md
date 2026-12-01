# AOT · S7 通用 no-ret 放宽（无 guest ret 的单元不要求 callee 全 structured）

- id: REQ-01M8QYD56FME3SM4KWRCZMZV4X
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/s7_noret.cpp#s7-noret/on
- tags: [emulator-lift, aot, perf, s7]

## 一句话

S7 的传递闭包对**没有 guest `ret`** 的单元做了一次多余的传染降级：`structured(F) = selfOk(F) && ∀C∈callees(F): structured(C)`。若 F 的单元里一条 guest `ret` 都没有，F 永远不会把控制权还给它的 guest caller，D53 的“caller 宿主帧没了 ⇒ 自己的 ret 不能落宿主 ret”前提不适用；此时只要求 `selfOk(F)`，不要求 callee 全 structured。`4122E0`（REIGN 主循环体）就是这个形态。**已实现、已缺省开启**。

## 判据（实现）

- 位置：`apps/emulator-lift/src/aot/lift_struct.cpp` 的 ③ fixpoint（`:917-937`），复用 `unit_ret[root].has_ret`。
- 规则：`if (noret_relax && !unit_ret[root].has_ret) continue;`（跳过 callee 传染；`self_reason` 仍无条件生效；`mustDispatchAt`/`inShimPage`/`ret_cleanup` 未动）。
- 开关：`lift-gen` **缺省 ON**；`--no-noret-relax` = 旧形状（8 份 `.ll` 逐字节相同）；`--noret-relax` 仍接受（显式开）。
- 代码提交：`040caca`（规则 + 守卫 + 变异）· `00af1a4`（缺省 ON）。

## 证据（2026-12-01，mac）

- `412290` / `4122E0` 的降级行都是 `reason=调用图传染`（`selfOk=true`）；`0x412290–0x413547` 的 `retn` = 0（6 条在 SEH funclet，独立单元）；`4122E0` 的 63 条变量 `ret` 全在 `s7_esc_*`，0 条 `popValue`。
- 生成期 OFF：`structurable=6411`、`host-call=2967`；ON：`7349`、`4018`（**+1051**）；`004122E0` 的 `[S7 downgrade]` 消失；`lift_cc_4122E0` 宿主 call **0→29**（含 `4B5230`/`404C20`）。
- 同帧 `place` A/B（mac，load 2.5–27.9，墙钟只作方向）：
  - OFF `iter = 10,359,482`；ON `6,665,141` / `6,619,865` ⇒ **−35.7% / −36.1%**，按 946,768 回合 = **3.90 / 3.95 次派发/回合**；
  - `insns` 稳定：窗口 269.42 M vs 270.94 / 269.38 M（+0.57% / −0.01%）；⑤ 整帧 309.34 M vs 309.92 / 309.33 M；
  - ON 的 `dispatch-top` 里 `4BBAB0` 仍在，`4B5230` / `404C20` **完全消失**（distinct EA 55/57 → 43/37）；
  - 墙钟 532.9 / 553.9 ms vs 590.2 / 553.3 / 564.3 ms，**持平到略低**；设备被第三方 Bazel 构建占满，不作判据。
- `--no-noret-relax` 全量生成：8 份 `.ll` + `split.txt`/`pin.h`/`table.inc` 与 OFF 基线**逐字节相同**（part00 `e708ae28…`）。

## 语义安全性（详见 `.tmp/aot-412290/s7-status.md` §3）

- S7 判据只决定“调用点用宿主 `call` 还是 `ret i32`”，不承担正确性：`emitRet` 永远弹真 guest 栈；宿主 call 后有 `%r == resume` 闸门；无-ret 单元不执行“弹返回地址”。
- 异常 / SEH 走块边界状态机（`take_control`），不做宿主 C++ 展开。
- 剩余风险：结构化链变深 ⇒ 宿主栈深度；mac 8 MB / win 32 MB。**未量**；若后续出现深递归栈问题，`--no-noret-relax` 是回退面。

## 守卫 / 门禁

- CTest `lift-s7-noret`：合成 3 单元 / 3 call / 1 ret；OFF 红 / ON 绿；自身不过的无-ret 单元仍不得进 structured；API 缺省 false 与显式 false 逐项同。**25 checks**。
- `tools/mutate-check.mjs`：`!has_ret` → `has_ret`；`--match s7-noret` **1/1 红**，收尾全量重建完成。
- `ctest -R 's7'` **4/4**；`ctest -R 'aot|lift-ir-gen|lift-ops-diff'` **14/14**；`pnpm test` **202 pass / 0 fail**；`pnpm verify` **448 pass / 0 fail / 2 skip**。
- 父级复跑：`lift-s7-noret` Passed；`pnpm test` 202/0；`ctest -R 's7'` 4/4。

## 未做 / 后续

- 未取得 clean 墙钟 A/B（设备被第三方构建占满）；win 侧 A/B 待设备空出。结构读数（`iter` −36%）已足够解释机制。
- 未量宿主栈最坏深度；`--no-noret-relax` 保留为回退面。
- 不覆盖 `4BBAB0`（`4B60C0` 的寄存器间接 call，要指向分析）与 `41284C`（opcode 间接派发）。
- `412290`→`4122E0` 的跨 component jmp 仍 `ret i32`（价值 0；`mustDispatchAt`/`emitJmp` 未动）。

## clean A/B（2026-12-01 13:53，Bazel 空闲后补测）

| run | 二进制 | pre/post load | `place` wall | `iter` | `insns` |
|---|---|---|---:|---:|---:|
| 7 | OFF | 2.78 / 5.02 | 568.909 ms | 10,844,219 | 279.94 M |
| 8 | ON | 2.46 / 1.96 | **501.930 ms** | **6,966,918** | 281.34 M |
| 9 | ON | 1.96 / 2.63 | **502.661 ms** | **6,958,975** | 281.07 M |

- clean wall **−11.7%**（⑤ 整帧 585.7 → 521.3/522.0 ms，−11.0%）；`iter` **−35.8/−35.9%**；
  `insns` +0.4–0.5%（⑤ 的离散内）；`boundary` 份额 34.6% → 35.9/36.4%（结构比稳定）。
- run-7 的 post-load 5.02 ⇒ OFF 的 wall 可能略偏高；`iter`/`insns` 是计数，不受负载影响。
- run-8/9 的 `out/emulator-lift-aot` 是缺省 ON 的二进制；run-7 是 OFF。两次 ON 的 `iter` 互差 0.1%。

## 2026-12-01 回退（crash 归因中）

`BUG · host fault`（`REQ-01M8R3ETJ451FNDEFPGP4VB2M6`）：用户 `out-user` 13:59 出现 host SIGSEGV。
起初疑似 no-ret host-call 帧泄漏，已把 `Options::noret_relax` 缺省**暂回退 OFF** 作为止血。
**2026-12-01 独立复核（`noret-safety`）排除了 no-ret**：5,312 个 lifted-call 站点 0 个缺 `icmp`，
caller 帧必被 `emitCallReturnCheck` 收回；崩溃栈是 `GuestHeap::alloc`（dshow `continueChain`），
无 `_lift_cc_*` 帧。⇒ 等 `crash-symbolize` 确认 ASLR slide 后，把缺省恢复 **ON**；
`host_callable` 只作为未来安全边际（代价 27.6% 宿主 call 站点、收益 0，不优先）。
