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
+ 不是派发入口 + 11 条 deny + 发射序 + 可达 ⇒ Q 入口不读 `%st`（用 P 出口快照的 SSA 值）；**P 的块出口 flush 照发** ⇒ store 一条不变。
`%st` load 174,378 → **146,459（−16.01%）**；store 0；`__text` −0.451%；指纹六项逐位同。

## B 级 · Phase 0 + 0.5 实测（2026-12-02 / win32 / `split8-O2-lto-abi`）

影子档 `--gpr-ssa-join-stats`（只统计、不发射），分母 = `exit-gpr-stores` **137,072**：

| 量 | Phase 0 | Phase 0.5（def 加严后） |
|---|---:|---:|
| `would-skip-total` | 9,832 | **14,517**（10.6%） |
| `over-s1` | 5,821 | **10,506** |
| 单前驱 / join | 1,716 / 8,116 | **2,831 / 11,686** |
| `deny-reload` / `deny-esc` | 3,511 / 123,721 | **5,007 / 117,540** |

- 逐桶守恒 `14,517 + 8 + 117,540 + 5,007 = 137,072`；`already-s1 = 4,011`（与实测 S1 逐位吻合）。
- 零副作用：带 / 不带 stats，**S0 与 S1 两条路 8 份 `.ll` 逐份 sha256 相同**。
- **Gate 0（`over-s1 ≥ 6,500`）通过**（161.6%）。⛔ `total ≤ 13,585` 已退役（模型口径与实现的池不嵌套）。

## Phase 1（单前驱 store 删除）· **已落地**（`--gpr-ssa-join`，缺省 OFF，硬依赖 A）

- 净删除 **1,745**（`removed 1745 / added 0`）；`deny-join 12,700` · `deny-carry 1,159`；`__text`（无 LTO 代理）−0.1329%。
- ★ **影子档的 `single`（2,769）≠ 净删除**：差额是"目标侧仍 live、出口缓存留不住"的槽 —— 不落 phi / 只删不增时只能搬 store（净 0）
  或菱形 1→2。⛔ 不要拿 `single` 当 Gate。
- 三轮复审各抓到一个**静默错**（都已修 + 夹具 + 修前红）：① div/`invalidateRegs` ⇒ `free` 链条件必须含 `exit_cache(t,s)`；
  ② `cmpxchg`/`shl [mem],cl` 的"kill 之后先读后写" ⇒ 新增 `needs_mem[t]`；③ SSE `movdqa/movaps` 的"同一 Insn 在 invalidate 之后重算 EA"
  ⇒ 观察面必须**从 emitter 派生**。
- **可维护性结论**：观察面做成**一张表**（`insnInvalidatesRegs` / `insnStopsMidBlock` / `insnHostCall` / `isObservationPoint`），
  `gprSiteOf` 只做表→site 映射、`esc` 只从它取；⛔ 不要再手写镜像 emitter（三轮洞的共同根因）。已知过度保守：rep `scas/cmps` 被标 host。
- 守卫：CTest `lift-gpr-ssa-join`（34 夹具 / 502 checks，含 13 个观察面核对形状）+ 两条变异实测红并点名 EA。
- ⚠ 两条断言退役：`actual == single`（源侧可抑制 ≠ 净删除）· `S1B1 == S0B1`（S1 与 B 只交 463、并集 5,293 ⇒「S1 ⊆ B」是错的）。

## Phase 2（join / phi）· 未做

- 面量：join **11,686** 槽（Phase 0.5 影子档），是 B 的主要收益；需要在 join 处发逐槽 `phi i32`、label 级前驱、all-clean 静态 deny、退化 jcc。
- **入口前必须先读**：`docs/03-emulator/aot-region-ssa-design.md`（B 节）· `phase0-report.md` / `phase1-report.md` 的逐桶与 `esc` 口径 ·
  本单 Phase 1 的三轮 blocker（它们在 Phase 2 会以同样方式出现，⛔ 不要再从"跑一遍看看"开始）。
- 判据：store 只减不增 · load 不增 · `__text` 不增 >0.05% · 语义指纹逐位同 · `S0B0` 与冻结基线逐字节同。

## 未做 / 待裁

- 跨 component 状态传递；call/ret 边界（→ `REQ-01M8RBYJ…` 阶段 1b）。
- `div/idiv` 的 `#DE` 与串操作的 `postdef`（Phase 0.5 的待核）。
- ⛔ 按 EA 特判；⛔ 用墙钟当 Gate（win32 本机需 ≥5 对交错才能判）。
