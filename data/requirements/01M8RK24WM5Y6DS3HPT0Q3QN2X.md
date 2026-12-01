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

## 读数

分母 = `%st` store 188,029 + load 174,378。普查（2026-12-01，只读 IR）：
严格档 **50,223 次访问（13.86%）**、hoist 档 63,069（17.40%）、天花板 106,705（29.44%）；
内部边 95,174（单前驱 63,335 / join 31,839）；region 覆盖 **99.64%** 的 guest 块（41,222 个 region，mean 1.80 块）。

## A 级（已落地，2026-12-01）

`--gpr-ssa` / `LIFT_AOT_GPR_SSA`（缺省 OFF）。判据 `cacheFree(P→Q)`：Q 的**归一化后 guest 级**前驱恰好一个 P
+ 不是派发入口（`gpr_entries_`，含 D21）+ 11 条 deny + 发射序 + 可达 ⇒ Q 入口不读 `%st`（用 P 出口快照的 SSA 值）；
**P 的块出口 flush 照发** ⇒ store 一条不变。

| 量 | OFF | ON |
|---|---:|---:|
| `%st` load | 174,378 | **146,459（−27,919，−16.01%）** |
| `%st` store | 188,029 | **188,029（0）** |
| `__text` | 14,782,572 | 14,715,920（−66,652，−0.451%） |
| lift `[x19]` load 槽 | 96,560 | 87,120（−9,440） |

2×2 正交：S0A0 174,378/188,029 · S0A1 146,459/188,029 · S1A0 174,378/184,018 · S1A1 146,459/184,018。
指纹：REIGN ④ slow-frame `insns` 极差 0.000091% · FELLOW 6 窗 0.00133–0.00137%（≤0.01% / ≤1%），六项逐位同。

★ 为什么 A 拿不到 store：`flushFree(P)` 要求 Q 单前驱 ⇒ 39,461 个唯一后继块里 **24,710（62.6%）的唯一后继是派发入口、
13,745（34.8%）是 join**（都是语义必需 deny）⇒ 只剩 **48 块 / 49 条 store**。契约原 Gate 的 store ≥2,700 与它自己的判据不自洽，已改判。

★ 结构性前提（实现期抓到的真 bug）：**内联子块（`x87p_*`/`s7_*`/`dv_*`/`st_*`/`cx_*`/`sse_*`）的 `br` 是所属 guest 块的出口**
（全量 21,916 条内联→guest 边）⇒ pred/succ 必须先归一化到 guest 块再判，否则真闭包生成硬红。

## B 级（未做）

join 处按槽做 `phi`，join 不再从 `%st` 读；store 侧的收益全在这一级（`[模型]` store 上界 11,693 条）。
前置：A 级的 pred/归一化/快照机器已就位；B 还要解决"多前驱快照怎么合流"（phi 或保守物化）。

## 判据 / 守卫

- 语义：`exit` / `frames` / `stop @ EA` / arena 三元组 / `table misses` 逐位同；slow-frame ④ `insns` ≤0.01%。
- 形状：`%st` load 静态计数下降、store 不变（A 级）、OFF 8/8 `.ll` 与冻结基线逐字节相同。
- 守卫：CTest `lift-gpr-ssa-edge`（顶层 pure，**11** 个夹具，含 call-resume 的 pre-call 快照与 x87p 内联前驱）；
  变异两条（多前驱当单前驱 / 入口块也 seed）实测红。

## 未做 / 不在本单

- B 级 join/phi；跨 component 状态传递；call/ret 边界（→ `REQ-01M8RBYJ…` 阶段 1b）。
- ⛔ 按 EA 特判；⛔ 不用墙钟当 Gate（本机 <5% 不可分辨）。
