# AOT · component 内 GPR 跨直连 CFG 边的 SSA/host-register + selective flush（先测量后扩展）

- id: REQ-01M8RBYJ8JS54DCEJHEKD0M6E9
- type: req
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, aot, perf, codegen, ssa]

## 一句话

把 translated component 内部的 GPR 状态，从当前“**每个 basic block 出口 flush 到 `%st`、下个 block 再 reload**”的模型，逐步改成**可跨直连 CFG 边传递的 SSA/host-register 状态**；同步加入 **GPR live-out / successor live-in 驱动的 selective flush**，并逐步细化 `%st`/`%cpu`/`%mem` 与 helper 的 alias / memory-effect contract，让 LLVM 能保留更多跨块 forwarding。多入口、dispatcher、shim、SEH、callback、间接控制流一律保留保守 materialization。

## 现状（实施前基线，2026-12-01）

- 每个 `lift_cc_*` 是 component 级 host 函数；`%st` 是 guest GPR 文件（`cpu_.r[0]` 别名）。
- `reg_cache_` 是**块内**缓存；每个 `bb_` 开头 `invalidateRegs()`；块出口 `flushRegs()` 写**全部 dirty** GPR；宿主调用/`ret i32` 前也 flush。
- 没有 GPR liveness：dirty 但后继不读的槽仍会 store；EFLAGS 已有 `computeFlagsLiveness` + 位级 `materialize`，是唯一已做 liveness 的状态。
- 已见的量级：4122E0 的 `%st` IR store/load 约 600–700 级，native 仍保留约 500–660；跨控制转移 reload 保活约 396 条；LLVM 只转发掉约 56 条（约 8% load / 20% store）。用 entry-kill/live_in 模型估算：内部边上约 **25,425 条 store（13.9% 的 `%st` store）**是目标 live_in 不含该槽的可省项——**尚未实现**。
- 直连边（同 component `br`）仍然 flush + 下一块 reload；没有跨块 SSA/phi；`tail call`/host call 是控制边，不是状态边。

## 任务（分阶段，先测量后扩展）

### 阶段 0 · 基线与度量（先做）

对**热点 component**（至少 `4122E0`、`42C5E0` 家族、`401080`、`48B4FC`，可按最新 profile 调整）和**真实高计算帧**（REIGN ⑤ / FELLOW 切换）记录：
- block transition 次数、GPR flush store / reload load 次数；
- dispatcher round-trip（`iter` / `ret i32` 出口）次数；
- retired instructions、cycles、IPC（可用 `perf stat` / `instruments` / 现有 profile；平台差异要注明）；
- 同一帧的 `insns` 指纹（guest 工作量不变）。
基线读数落 docs 或需求单正文（命令 + 读数 + 日期 + 平台），⛔ 不拿静态计数冒充动态收益。

### 阶段 1 · selective flush（低风险先落）

- 对**已知直连 CFG 边**（同 component `br`，先单前驱/单后继，再推广到多前驱）计算 successor `live_in`；块出口只 flush `dirty ∩ live_out`。
- 目标：先消除已确认的 dead store（阶段 0 的 25,425 条量级）；不改变任何 guest 可见语义。
- 保守边界：多入口/`switch` case 目标、dispatcher 入口、宿主调用前、`ret i32`、SEH、callback、间接控制流、shim 一律**仍全量 materialize**；先不碰这些路径。
- 先 opt-in（`--gpr-live-flush` 或等价开关，缺省 OFF）；OFF 时 8 份 `.ll` 逐字节不变；先统计不发射也行。

### 阶段 2 · 跨直连边保留 SSA/host-register

- 对**单前驱 + 单后继 + 目标不是 entry/switch case**的直连边，保留 `reg_cache_`（不清空、不 flush），让值以 SSA 形式跨过 `br`；有 join/多前驱时用 `phi` 或保守 materialize。
- 只覆盖直连 CFG 边；**不**先动跨 component call/tail-call、dispatcher-entry specialization、间接控制流。
- 入口仍可被 dispatcher 直接从中间进入：只有“该块不是任何 entry、且该边是唯一前驱”的边才允许保留；判据必须可静态复核。

### 阶段 3 · alias / memory-effect contract（风险最高，单独评估）

- 逐步细化 `%st` / `%cpu` / `%mem` 与 `lift_tick` / `lift_dyn` / `lift_note_write` / shim / `lift_one` 的 alias 与 memory-effect：
  - `%st` 是 `%cpu` 的内部别名，不能简单对两者都加 `noalias`；
  - 先证明“某 helper 不读/不写哪些槽”，再缩窄其 effect；⛔ 不靠猜测加 `noalias`/`alias.scope`。
- 目标：让 LLVM 能在 helper 调用周围保留更多跨块 forwarding；任何 contract 必须有反例测试/守卫。

### 阶段 4 · 按数据决定是否扩展

只有阶段 0–3 的 cycles/IPC/retired 读数证明有收益时，才评估：
- 跨 component 的 call/tail-call 状态传递；
- dispatcher-entry specialization（已知入口的薄入口）；
- 多入口块的 phi/状态缓存。
⛔ 不在本单默认做；先看数据。

## 判据 / 守卫

- 语义：`exit` / `frames` / `stop @ EA` / arena 三元组 / `table misses` 逐位相同；`lift-ops-diff` / AOT 语义用例 / `pnpm test` / `pnpm verify` 全绿。
- 形状：`%st` store/load 的静态计数、native `ldr/str [x19]` 计数、`__text`/objdump 指令数；阶段 1 要求 store 有明确下降，阶段 2 要求跨边 reload 下降。
- 每个阶段一个 opt-in 开关；OFF 逐字节不变；先红后绿（改动前该守卫红）。
- 多入口/SEH/callback/间接/shim 的 conservative path 必须有专门用例，证明它们仍全量 materialize。
- 性能读数只在 release、干净机器、交错 A/B、≥3 对、中位数；mac/win 分开记，⛔ 不跨平台搬绝对 ms。

## 未做 / 不在本单

- 不先做跨 component call/tail-call 的状态传递（阶段 4 才评估）。
- 不做 per-EA 特判；不做“所有块都不清缓存”的全局改动。
- 不替 `%st`/`%cpu` 的别名关系下未经证明的 `noalias`。
- 不把阶段 1 的 dead store 模型量（25,425）当成已实现收益。
