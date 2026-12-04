# AOT · gprRWOf.write 是欠近似的「确定整写」⇒ region B 实测比模型低 27%（push/pop/ALU/串操作/div 的 GPR 目的不算 def）

- id: REQ-01M8SA66SSZ2CJN5Y695D89ZCE
- type: req
- status: done
- parent: REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X
- done_reason: gprRWOf 的 write 只加「无条件 32 位整写」族（逐族依据在 gprRWOf 注释 + phase0.5-report §1/§5）；不加条件写/partial/div 停机/串操作。读数：缺省 IR 8/8 份 .ll sha256 不变；A（load 146,459）与 S1（store 184,018）前后逐字节相同；B over-s1 5,821→10,506；ctest 155/155、pnpm test 203/203。没有独立新守卫（口径修正而非新能力）——由 lift-gpr-live-flush / lift-gpr-ssa-edge 两条既有 CTest 与零 IR 证明兜底。
- tags: [emulator-lift, aot, codegen, liveness]

## 一句话

`gprRWOf` 的 `write`（"确定整写"）是**欠近似**的：`push`/`pop`/ALU 运算/串操作/`div` 的 **GPR 目的**都不算 def。
这在 liveness 方向上是安全的（少算 def ⇒ 多算 live），但它是 region B 实测比模型低 **26.9%** 的唯一主因
（`would-skip-total` 模型 13,585 → 实测 9,923；ESP 槽 1,702 → 124；单前驱 4,012 → 1,727）。

## 证据（2026-12-02 / win32）

- 口径落点：`apps/emulator-lift/src/gen/lift_gen_emit.cpp#gprRWOf`（`write` 位图只在"确定整写"时置位）。
- Phase 0 实测（`--gpr-ssa-join-stats`，真闭包）：`total 9,923 / over-s1 5,912 / 单前驱 1,727 / join 8,196`；
  同一套分析里 **S1 的 4,011 复算逐位吻合**（`s1-mask-mismatch=0`）⇒ 差不是实现 bug，是**模型与实现的 def 定义不同**。
- 出处：`REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X`「B 级 · Phase 0 实测」。

## 要回答的（未做，先测量后决定）

1. **能不能安全加严**：把哪些指令的 GPR 目的提升为 def 是**可证**的（例：32 位 `add/sub/and/or/xor/mov` 的寄存器目的、
   `push`/`pop` 对 ESP 的整写、`mul/div` 的 EAX/EDX、串操作对 ESI/EDI/ECX）？每条要给**依据**（Intel SDM 语义 + 该指令在
   `gprRWOf` 里现在的分类），⛔ 不要"看着像"。
2. **影响面**：`write` 同时喂给 A 的 `cacheFree` deny 与 B 的 `avail`/`esc` ⇒ 加严会改变**A 的读数**（A 现在 load −16.01%）。
   必须先量"加严后 A 的 load/store/`__text` 各变多少"，⛔ 不许在没量之前动 A。
3. **风险**：把"其实没写满"的指令当 def ⇒ `avail` 以为有值、实际是旧值 ⇒ **静默删错 store**。所以每条都要能指出
   "该指令确实写满目标寄存器"的判据（宽度/前缀/REX 组合）。
4. **判据**：加严后 B 的 `would-skip-over-s1` 能回升多少（对照 6,500 的 Gate）；A 的 load 不增、`__text` 不增 >0.05%、
   语义指纹逐位同；S1 的 4,011 不许变（它是独立可复算的），变了就说明加严碰坏了别的口径。

## 未做

- 不改 `gprRWOf` 的现有分类；不重跑 B 的发射阶段；不动 Gate 阈值。
