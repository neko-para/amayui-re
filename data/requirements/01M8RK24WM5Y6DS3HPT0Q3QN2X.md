# AOT · region 内 SSA：单入口 region 内部按 SSA/phi 传递，%st 访问收到 region 边界（load 侧 26.8%）

- id: REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X
- type: req
- status: doing
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- verify: apps/emulator-lift/tests/lift_gpr_ssa_edge.cpp#lift-gpr-ssa-edge
- tags: [emulator-lift, aot, perf, codegen, region]

## 一句话

把 component 内部**单入口 region** 的 `%st` 访问收进 region 边界：内部用 SSA/phi 传递，只在边界物化。
分两级：**A 级 = 单前驱边按 SSA 传值（只省 load，已落地）**；**B 级 = join 用 phi（store 侧收益在这里）**。

## A 级（已落地，2026-12-01）

`--gpr-ssa` / `LIFT_AOT_GPR_SSA`（缺省 OFF）。判据 `cacheFree(P→Q)`：Q 的**归一化后 guest 级**前驱恰好一个 P
+ 不是派发入口（`gpr_entries_`，含 D21）+ 11 条 deny + 发射序 + 可达 ⇒ Q 入口不读 `%st`（用 P 出口快照的 SSA 值）；
**P 的块出口 flush 照发** ⇒ store 一条不变。`%st` load 174,378 → **146,459（−16.01%）**，store 0，`__text` −0.451%。
指纹六项逐位同（REIGN ④ `insns` 极差 0.000091%）。2×2 正交矩阵见 `docs/03-emulator/aot-gpr-ssa-evaluation.md` §10。

## B 级 · Phase 0 + 0.5 实测（2026-12-02 / win32 / `split8-O2-lto-abi`）

影子档 `--gpr-ssa-join-stats`（**只统计、不发射**）在真闭包上，分母 = `exit-gpr-stores` **137,072**：

| 量 | Phase 0 | Phase 0.5（def 加严后） |
|---|---:|---:|
| `would-skip-total` | 9,832 | **14,517**（10.6%） |
| **`over-s1`**（B 相对 S1 的增量） | 5,821 | **10,506** |
| 单前驱 / join | 1,716 / 8,116 | **2,831 / 11,686** |
| `deny-reload` | 3,511 | **5,007** |
| `deny-esc`（exit/prop） | 123,721（86,718/37,003） | **117,540（86,718/30,822）** |
| `already-s1`（与实测 S1 逐位吻合） | 4,011 | **4,011** |

- **逐桶守恒**：`14,517 + 8 + 117,540 + 5,007 = 137,072` ✓；迁移审计闭合（esc 少的 6,181 = 进 skip 4,685 + 进 reload 1,496）。
- **零副作用**（硬自检，独立复审换输入复跑）：带 / 不带 stats，**S0 与 S1 两条路上 8 份 `.ll` 逐份 sha256 相同**，且与改动前基线相同。
- **Gate 0（`over-s1 ≥ 6,500`）在 Phase 0.5 后通过**（10,506 = 161.6%）。
- ⛔ **`total ≤ 13,585` 这条断言退役**：13,585 是 `region_b_model.mjs` 的口径（region 支配切分 + 它自己的 def 集），
  与实现的"块出口 dirty 槽"池（137,072）**不嵌套**；Phase 0 已把它降级为模型乐观值，改由逐桶守恒 + `already-s1 == S1` 兜底。

## B 级 · 设计裁决（2026-12-02，设计复审后定；细节见 `docs/03-emulator/aot-region-ssa-design.md`）

1. **只删"值在 region 内死掉"的块出口 store**，让下游从 seed/phi 取值；⛔ 不搬 store（菱形 1→2）、⛔ 不跨 component、⛔ 不碰 slot 8。
2. **`esc` 按"块内第一个观察点"算**（屏障 = 宿主调用 / `emitStop` / shim / intrinsic / hook / dropped / `invalidateRegs` 合并点），
   块公式 `e = (ALL & ~predef) | (esc[w] & ~def[w])`；`stopped_mid` 的**前驱**也要保护。
   ★ 原设计"取最后一个 + `& ~def[w]`"会漏"w 中途调用、之后又写该槽"⇒ 宿主读旧值**静默错**。
3. `avail`（must）与 `esc` 必须是 **worklist 不动点**；块中途屏障要 `postdef`；`invalidateRegs` 合并点 kill。
4. `dirty` 快照必须在 `flushBlockExit` **之前**取（现有落点在 flush 之后，dirty 已清）。
5. liveness 要为 B 也算（只在 S1/stats 时算 ⇒ `S0B1` 下 `gpr_live_` 为空）。
6. **all-clean join 必须静态 deny**（phi 不发但 `avail` 为真 ⇒ 空 cache + 下游硬错）。
7. 开关 `--gpr-ssa-join` / `LIFT_AOT_GPR_SSA_JOIN`，**缺省 OFF**，硬依赖 A；B ON 时唯一允许新增的行是 `phi i32`
   （A 的 `storeInvariant` 只在 B OFF 适用）；B 还会顺带删 join 入口的 load ⇒ 允许 diff 要加"删 load"。

## 落地顺序（Gate 0 已过）

- **Phase 1**：单前驱（**2,831 条**、不需要 phi；只删 store 行，A 的"只删行"子序列合同直接可用）——下一步。
- **Phase 2**：join / phi（**11,686 条**）+ label 级前驱 + all-clean + 退化 jcc。
- 判据：store 只减不增 · load 不增 · `__text` 不增 >0.05% · 语义指纹（`exit`/`frames`/`stop @ EA`/arena/`table misses`）逐位同；
  `S0B0` 与冻结基线逐字节同；`S1B1 == S0B1`（比 store/load/phi 行 + 逐 label 槽集合）。
- 夹具缺口（复审指出）：后继块中途宿主调用 · `esc` 跨 ≥2 块/后向边 · `stopped_mid` 作观察点 · hook/shim/intrinsic/dropped 作后继 ·
  前驱屏障后的 def · 单前驱 dirty 链 · all-clean join · `S1B1==S0B1`。

## 未做 / 待裁

- 跨 component 状态传递；call/ret 边界（→ `REQ-01M8RBYJ…` 阶段 1b）。
- `div/idiv` 的 `#DE` 中途停机与串操作的 `postdef` 污染（Phase 0.5 的待核，见 `REQ-01M8SA66SSZ2CJN5Y695D89ZCE` 报告）。
- ⛔ 按 EA 特判；⛔ 用墙钟当 Gate（win32 本机需 ≥5 对交错才能判，见 `.tmp/win-baseline/measure.md`）。

## Phase 1（单前驱 store 删除）· 现状（2026-12-02，待复审/未进库）

- **实测净删除 = 1,745（added 0）**；`deny-join 12,755` · `deny-carry 1,171`；影子档 `single 2,781`（B OFF 口径）。
  ★ 影子档的 `single` 是"**源侧可抑制**"，不等于净删除：差额是"目标侧仍 live、出口缓存留不住"的槽 ⇒ 不落 phi / 只删不增时只能搬 store（净 0）。
- **复审抓到并已修的 blocker**：clean seed 撞 `invalidateRegs` 类（div / mem-shift / shld / cmpxchg / SSE-align / 非 rep 串）与 div `#DE`
  ⇒ 被删 store 既不在内存也不在出口快照 ⇒ 后继 `load %st` 读旧值（静默错；真实闭包 7 处，`bb_453B7C/s0` 等）。
  修法：`free` 链条件加 `exit_cache(t,s)`（`stopped_mid ? 0 : (obs_kill ? postdef : (avail|def))`，与 `avail` 同口径）+ `Div/Idiv` 进 `esc`；
  夹具 4 条修前红（`#12/#13/#14/#15`）。
- **「`S1 ⊆ B`」是错的**：Phase 1 的 1,745 与 S1 的 4,011 只交 **463**（并集 5,293）⇒ `S1B1 == S0B1` 只在**合成夹具**成立，
  真实闭包 8/8 不同。那两条断言已退役；只在**完整 B（含 join）**上才可能成立。
