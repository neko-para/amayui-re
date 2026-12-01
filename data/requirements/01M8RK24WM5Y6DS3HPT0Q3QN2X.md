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

★ 结构性前提（实现期抓到的真 bug）：**内联子块（`x87p_*`/`s7_*`/`dv_*`/`st_*`/`cx_*`/`sse_*`）的 `br` 是所属 guest 块的出口**
（全量 21,916 条内联→guest 边）⇒ pred/succ 必须先归一化到 guest 块再判。

## B 级 · 模型（2026-12-02 普查，**订正 CTX 的 11,693**）

分母 store 188,029：`st_removed` 16,327 → 减 slot 8（261）→ GPR-only 16,066 → 减必须保留（deny 2,481）
⇒ **可实现上界 13,585**；其中 S1 本来能删 4,824（模型）/ 4,011（实测），**只有 B 能拿到的增量 8,761**；
单前驱 4,012 · join 9,573；交叉 S1∩free 1,598 / S1∩join 3,226 / 须B∩free 2,414 / 须B∩join 6,347。

⛔ `CTX.md` 的「上界 11,693 · 占 store 1.06%」两处都错：11,693 不从归档脚本可复现（最近 `st_int_naive_free=11,701`），且 11,693/188,029 = 6.22%。

## B 级 · Phase 0 实测（2026-12-02，win32）：**Gate 0 未过**

影子档 `--gpr-ssa-join-stats` 在真闭包上（`split8-O2-lto-abi`）：

| 量 | 模型 | 实测 | 差 |
|---|---:|---:|---|
| `would-skip-total` | 13,585 | **9,832** | −27.6% |
| `would-skip-over-s1` | 8,761 | **5,821** | −33.6% |
| 单前驱 | 4,012 | **1,716** | −57% |
| join | 9,573 | **8,116** | −15% |
| `deny-reload` | 2,481 | **3,511** | +42% |
| S1 本可删 | 4,824（模型）/ 4,011（实测） | **4,011**（S1 档 `s1-mask-mismatch=0`；S0 档空转未验） | — |

- **影子档零副作用**（硬自检）：带 / 不带 `--gpr-ssa-join-stats`，8 份 `lift_aot.part0*.ll` **逐份 sha256 相同**，且与改动前基线逐份相同（`lift_aot.split.txt` 同）。
- **Gate 0（`over-s1 ≥ 6,500`）不通过**（5,821，差 679 / 10.4%）。`deny-reload` 也从 2,481 升到 3,511（同一 def 口径）。原因**不是**实现 bug：模型把 `push`/`pop`/ALU/串操作/`div` 的
  GPR 目的算作 def，而 `gprRWOf` 的 `write` 是**欠近似的"确定整写"**（`lift_gen_emit.cpp` 的 `:267-272` 口径）⇒
  模型是**乐观上界**，实测是**安全数字**。⇒ 13,585 / 8,761 应降级为"模型乐观值"，不再当判据依据。
- 组合值：B+S1 = **9,923 条 store**（188,029 的 **5.28%**）；单前驱 1,727（0.92%）· join 8,196（4.36%）。
- ⇒ **裁决：phi 发射阶段暂不落**（Gate 未过，⛔ 不为凑数改判据）。下一步三选一：① 只落**单前驱**（1,727 条、0.92%，不要 phi，复用 A 的 seed/删行）；② 先**加严 `write` 口径**（`REQ-01M8SA66SSZ2CJN5Y695D89ZCE`）再重测；③ 把 B 收口成"机器 + 影子档"（分析可复用，发射不做）。

## B 级 · 设计裁决（2026-12-02，独立设计复审后定；细节见 `docs/03-emulator/aot-region-ssa-design.md`）

1. **只删"值在 region 内死掉"的块出口 store**，让下游从 seed/phi 取值；⛔ 不搬 store（菱形 1→2）、⛔ 不跨 component、⛔ 不碰 slot 8。
2. **`esc` 按"块内第一个观察点"算**：屏障 = 宿主调用 / `emitStop` / shim / intrinsic / hook / dropped / `invalidateRegs` 合并点；
   块公式 `e = (ALL & ~predef) | (esc[w] & ~def[w])`。★ 原设计"取最后一个 + `& ~def[w]`"会漏"w 中途调用、之后又写该槽"⇒ 宿主读旧值**静默错**。
   `stopped_mid` 是块内观察点 ⇒ 它的**前驱**也要保护。
3. `avail`（must）与 `esc` 必须是 **worklist 不动点**（⛔ 不能按 EA 序单趟）；块中途屏障要 `postdef`；`invalidateRegs` 合并点 kill。
4. `dirty` 快照必须在 `flushBlockExit` **之前**取（现有落点在 flush 之后，dirty 已清 ⇒ 照抄会把 seed 全标 clean）。
5. liveness（`use/def/succs/escape`）要为 B 也算（现在只在 S1/stats 时算 ⇒ `S0B1` 下 `gpr_live_` 为空）。
6. **all-clean join 必须静态 deny**（phi 不发但 `avail` 为真 ⇒ 空 cache + 下游硬错）。
7. 开关 `--gpr-ssa-join` / `LIFT_AOT_GPR_SSA_JOIN`，**缺省 OFF**，硬依赖 A；B ON 时唯一允许新增的行是 `phi i32`（A 的 `storeInvariant` 只在 B OFF 适用）；
   B 还会顺带删 join 入口的 load ⇒ 允许 diff 要加"删 load"。

## 落地顺序与 Gate

- **Phase 0（做中）**：三个静态分析 + 影子档 `--gpr-ssa-join-stats`（只统计不发射；8 份 `.ll` 必须逐字节不变）。
- **Gate 0**：计数器拆 `would-skip-total` / `would-skip-over-s1`；**Gate 用 over-s1 ≥ 6,500**（≈8,761 的 74%），
  并断言 `total ≤ 13,585`、deny 桶合计 == 2,481。⛔ 不为凑数改判据。
- **Phase 1**：先落**单前驱**（模型 4,012 / 增量 2,414；只删 store 行，A 的子序列合同直接可用）。
- **Phase 2**：phi / label 级前驱 / all-clean / 退化 jcc（9,573 / 增量 6,347）。
- 语义判据：`exit`/`frames`/`stop @ EA`/arena/`table misses` 逐位同；`insns` 只作护栏。形状：store 只减不增、load 不增、`__text` 不增 >0.05%。
- 夹具清单（复审指出的 8 个缺口）见 `docs/03-emulator/aot-region-ssa-design.md` 的 B 节。

## 未做 / 不在本单

- 跨 component 状态传递；call/ret 边界（→ `REQ-01M8RBYJ…` 阶段 1b）。
- ⛔ 按 EA 特判；⛔ 用墙钟当 Gate（win32 本机需 ≥5 对交错才能判，见 `.tmp/win-baseline/measure.md`）。
