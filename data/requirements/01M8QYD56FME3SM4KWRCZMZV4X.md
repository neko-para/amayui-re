# AOT · S7 通用 no-ret 放宽（无 guest ret 的单元不要求 callee 全 structured）

- id: REQ-01M8QYD56FME3SM4KWRCZMZV4X
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/s7_noret.cpp#s7-noret/on
- tags: [emulator-lift, aot, perf, s7]

## 一句话

S7 的传递闭包对**没有 guest `ret`** 的单元做了一次多余的传染降级：`structured(F) = selfOk(F) && ∀C∈callees(F): structured(C)`。若 F 的单元里一条 guest `ret` 都没有，F 永远不会把控制权还给它的 guest caller，D53 的“caller 宿主帧没了 ⇒ 自己的 ret 不能落宿主 ret”前提不适用；此时只要求 `selfOk(F)`，不要求 callee 全 structured。`4122E0`（REIGN 主循环体）就是这个形态。

## 证据（2026-12-01，HEAD 820bb04，mac，生成期 + IR）

- `412290` / `4122E0` 的生成期降级行都是 `reason=调用图传染`；按 `lift_struct.cpp:938-939` 的“首因优先”，这证明二者 `selfOk=true`，不是自身 esp 失败。
- `0x412290–0x413547` 的 `retn` = **0**；6 条在 `0x413551+` 的 SEH funclet（独立单元）。`lift_cc_4122E0` 的 63 条变量 `ret` 全在 `s7_esc_*`（`%r != resume` 上抛），0 条 `popValue`。⇒ 二者确实 `__noreturn`。
- `4122E0` 有 76 个 guest 静态 call / 55 个根；其中 **24 个根 / 29 个站点**的 callee 是 structured。热路径上只有 `4B5230` / `404C20` 两对（各 2 次派发/回合）；`4BBAB0`（定时器泵）仍卡 `4B60C0`，`41284C` 是 opcode 间接派发。
- 同帧 mac window（load 48，仅结构比）：`wall 590.222 ms / iter 10,359,482 / lift 56.9% / boundary 33.8% / shim 8.4%`；`boundary 19.3 ns/派发`。no-ret 去掉 3.5–4 次/回合 ≈ **11–12% 的结构性上界**（win 上按同样 boundary 份额估 7–12%）。13.4 派发/回合的旧数字不成立（实测 ~10.9）。

## 判据（实现）

- 位置：`apps/emulator-lift/src/aot/lift_struct.cpp` 的 ③ fixpoint（约 `:917-937`）。复用已算好的 `unit_ret[root].has_ret`（`:490-560` 已按 component 统计）。
- 规则：`if (noret_relax && !unit_ret[root].has_ret) continue;`（跳过 callee 传染；`self_reason` 仍无条件生效）。
- **保留**：`selfOk`、`mustDispatchAt`、`inShimPage`、`ret_cleanup` 的现有口径；⛔ 不改 `emitRet` / `emitCall` 的发射形状。
- 开关：**运行期** `lift-gen --noret-relax`，缺省 **OFF**（`Options::noret_relax = false`）；OFF 时 8 份 `.ll` 与现状逐字节相同。A/B 正向后另开一条提交把缺省翻 ON（加 `--no-noret-relax` 回退面）。
- ⛔ 不做显式 `noreturn` 注解 / EA 白名单：`lift-gen` 不读这类输入，按 EA 特判违 `AGENTS.md` §12.5/§9。

## 语义安全性（D53 论证；详见 `.tmp/aot-412290/s7-status.md` §3）

- S7 判据只决定“调用点用宿主 `call` 还是 `ret i32`”，**不承担正确性**：`emitRet` 永远弹真 guest 栈（`popValue` 读运行时 esp），每个宿主 call 后都有 `%r == resume` 闸门；无-ret 单元连“弹返回地址”这一格都不执行。
- 异常 / SEH 走块边界状态机（`aot_run.cpp` 的 `take_control`），不做宿主 C++ 展开；`tail call` 只用于跨 component `jmp`/`jcc`，不改变本规则。
- 风险：结构化链变深 ⇒ 宿主栈深度。mac 默认 8 MB（win 32 MB）；A/B 时量一次最坏深度，未量前缺省保持 OFF。

## 守卫

- 新 CTest `lift-s7-noret`（顶层 `add_test`，pure 档）：合成 `GenComponent`（3 单元 / 3 call / 1 ret）直接调 `analyzeStructure`；断言：
  1. OFF：F 在 `reason` / `contagious_from=kG`，两个站点都 `dispatch`；
  2. ON：F 在 `structured`，到 H 的站点 `host`、到 G 的仍 `dispatch`；
  3. 自身不过的无-ret 单元 F2 仍不得进 `structured`；
  4. 缺省参数 = OFF。
- `tools/mutate-check.mjs` 新条目：`!has_ret` → `has_ret`；`--match s7-noret` 实测 **1/1 红**，收尾全量重建完成。
- 先红后绿：翻转判据 ⇒ `25 checks, 6 failures` exit 1；还原重建 ⇒ `25 checks, 0 failures` exit 0。

## 读数（2026-12-01，mac，当前 HEAD + 实现）

- OFF：`unit roots=10980 self-pass=9533 structurable=6411`（contagion 3122）；`host-call=2967`。
- ON：`structurable=7349`（contagion 2184）；`host-call=4018`（**+1051**）、`other-dispatch 17104→16053`；`004122E0` / `00412290` 的 `[S7 downgrade]` 消失；`lift_cc_4122E0` 宿主 call **0→29**、`ret i32 <常量>` 85→56。
- `ctest -R 's7'` 4/4；父级复跑 `lift-s7-noret` Passed 0.01 s；`pnpm test` 202 pass / 0 fail；`pnpm verify` 448 pass / 0 fail / 2 skipped。

## 收口 / 下一步

能力已落地并挂守卫；**缺**同帧 clean A/B（设备被第三方 Bazel 构建占满）+ 宿主栈最坏深度。A/B 读数 `iter` 应降 ~3.5–4/回合；若方向为正，再翻缺省 ON。若 A/B 不成立，保留 OFF + `done_reason` 写“正确但本机无读数收益”。

## 未做

- 不覆盖 `4BBAB0`（`4B60C0` 的寄存器间接 call，要指向分析）与 `41284C`（opcode 间接派发）。
- 不做“单元根必须是函数入口”的同类放宽（另单）。
- `412290`→`4122E0` 的跨 component jmp 在 ON 下仍 `ret i32`（`mustDispatchAt`/`emitJmp` 口径未动）；价值 0，单独看。
