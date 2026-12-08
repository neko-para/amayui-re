# AOT · component 内 GPR 跨直连 CFG 边的 SSA/host-register + selective flush（先测量后扩展）

- id: REQ-01M8RBYJ8JS54DCEJHEKD0M6E9
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/lift_gpr_live_flush.cpp#lift-gpr-live-flush
- tags: [emulator-lift, aot, perf, codegen, ssa]

## 一句话

把 translated component 内部的 GPR 状态，从「每个 basic block 出口 flush 到 `%st`、下个 block 再 reload」改成按需传递；并把可省的物化按数据逐段收掉。多入口、dispatcher、shim、SEH、callback、间接控制流一律保留保守 materialization。

## 现状（2026-12-01 实测基线）

- 每个 `lift_cc_*` 是 component 级 host 函数；`%st` 是 guest GPR 文件（`cpu_.r[0]` 别名）。
- 全量 `repo:apps/emulator-lift/src/aot` 的生成物（8 份 `.ll`）：`%st` store **188,029** / load **174,378**；
  按出口 store：br→非case 18,431 · br→case 166 · jcc 36,006 / 4,279 · `ret i32 <const>` 57,215 ·
  `ret i32 %t` 32,827 · 宿主调用前 39,103。
- ★ **正文旧前提（store 296,036 / load 262,302 / dead-store 25,425 = 13.9%）不可复现**，
  实测模型只有 2,382（保守）/ 3,166（精确）；证据与命令见 `repo:docs/03-emulator/aot-gpr-ssa-evaluation.md` §1。
- 直连边（同 component `br`）仍 flush + 下一块 reload；没有跨块 SSA/phi。

## 阶段 1 · selective flush（**已实现，opt-in 缺省 OFF**）

`--gpr-live-flush` / `LIFT_AOT_GPR_LIVE_FLUSH`：按目标块 GPR `live_in` 过滤块出口回填；
11 条否定清单（派发入口集 / switch case / 宿主调用 / 两种 `ret` / 间接控制流 / SEH / shim 续延 / 块中途停机）一律全量；
jcc 取两臂交集；partial 8/16 位写算 read。生成期硬检查兜底（被跳过的 `(edge,slot)` 目标首访问必须是 store）。

读数（mac arm64 / RelWithDebInfo / split8-O2-lto-abi）：store **188,029 → 184,018（−4,011，−2.13%）**、
`__text` −19,104 B（−0.134%）、lift `[x19]` store 槽 53,689 → 52,218；OFF 逐字节 8/8 同。
⇒ 静态上界 ≈1.3–1.7% store、native ≈0.05%，**不能以墙钟为 Gate**。

## 阶段 2 · 跨边保 SSA → **已拆到 `REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X`**

普查（`region_census.py`，只读 IR）显示：单入口 region 覆盖 **99.64%** 的 guest 块，
region 内 SSA 的模型收益 **50,223 次访问（13.86%）**，其中 **load −46,742（26.80%）**、store −16,327（8.68%）——
是阶段 1 的 8.2×，且「内部边 join 只占 28%」。⇒ 阶段 2 的一般形态（含 phi）并入那一单，不在本单重复。

## 阶段 3 · alias / memory-effect contract（未开始，风险最高）

细化 `%st` / `%cpu` / `%mem` 与 `lift_tick` / `lift_dyn` / `lift_note_write` / shim 的别名与 memory-effect：
`%st` 是 `%cpu` 的内部别名，⛔ 不能对两者都加 `noalias`；先证明「某 helper 不读/不写哪些槽」再缩窄。
目标：让 LLVM 在 helper 调用周围保留更多跨块 forwarding。任何 contract 必须有反例测试/守卫。

## 阶段 4 · 按数据决定是否扩展

已测到的派发构成（`attribution.md`，静态站点）：回派发器 **22,207** = ret 4,762 + call 16,049 + jmp 1,396；
其中 **66.2% 来自「自身能过 S7 判据、只因调用图传染降级」的单元**（2,184 个，最长链 8 层，
单个 `004BEDC0` 毒化 240 个）。设计复审判定：传染条款可删（保留发射器按站点的 `structuredRoot(owner)`），
模型 +10,387 个宿主 call —— 见 `REQ-01M8N2437D0YK0S3YMR0PCQCSP` 的后续与新增单。
⇒ 跨 component 的状态传递 / dispatcher-entry specialization 仍待阶段 3 之后的数据。

## 判据 / 守卫

- 语义：`exit` / `frames` / `stop @ EA` / arena 三元组 / `table misses` 逐位相同；
  slow-frame ④ `insns` 极差 ≤0.01%（基线 0.00024%）。
- 形状：`%st` store/load 静态计数、native `[x19]` 槽计数、`__text`；OFF 逐字节不变。
- 每个阶段一个 opt-in 开关；先红后绿；`mutate-check` 每条点名机制（⛔ 不断言当前数字）。
- 性能读数只在 release、交错 A/B、≥3 对、中位数；本机墙钟 <5% 不可分辨（loadavg 中位 6.5，≤3 的采样 0/56）。

## 阶段 1b · call 边界按 `callee ∪ resume` 收紧（2026-12-01 实测，**要做，排在 1 之后**）

**call / ret 边界按 ABI 或按读分析收紧物化**：
- 16,049 个回派发器 call 站点今天的 dirty store 共 **52,959** 条，其中 **esp 29,001（54.8%）**——任何跨派发边界都必须物化；
- 真实读分析 `dirty ∩ (callee_live_in ∪ resume_live_in)` 只省 **3,200 条 = 全部 store 的 1.70%**（把动态 `ret` 也算 ALL 则 1,820）；
- "callee 不读 eax/ecx/edx"的 ABI 版本能省 14,023 条，但差值 **70.3% 是 ecx**：本二进制 `__thiscall` 2,910 个函数（`this` 在 ecx），
  直接用会**静默把 `this` 变成旧值**；
- `ret i32 %t` 侧 31,174 条，即使按"该函数所有静态调用者的 resume 之并"算上限也只有 2,719（8.7%），且目标运行期决定 ⇒ 不可直接用。
⇒ **做**（真实减少 3,200 = 1.70%，liveness 机器已存在）。公式 `dirty ∩ (live_in(callee 入口) ∪ live_in(resume 块))`；
`callee 入口` 从目标块自己的代码算（⛔ 不用 ABI 假设）；`lift_dyn` / shim / `ret i32 %t` / 间接控制流 / `lift_one` 仍 **ALL**。
守卫照阶段 1（按槽集合、先红后绿、OFF 逐字节）；模型上界 3,200，实测远低要如实记账，⛔ 不放宽判据凑数（证据 `entry-livein.md`）。

## 未做 / 不在本单

- 跨 component call/tail-call 的状态传递（阶段 4 才评估）。
- per-EA 特判；「所有块都不清缓存」的全局改动。
- 未经证明的 `noalias` / `alias.scope`。
- ⛔ 不把 25,425 当已实现收益（不可复现）。
