# AOT · region 内 SSA：单入口 region 内部按 SSA/phi 传递，%st 访问收到 region 边界（load 侧 26.8%）

- id: REQ-01M8RK24WM5Y6DS3HPT0Q3QN2X
- type: req
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [emulator-lift, aot, perf, codegen, region]

## 一句话

把 component 内部**单入口 region**（支配子树，内部块都不是 entry）里的 `%st` 访问收进 region 边界：region 内部用 SSA/phi 传递，只在 region 出口保留必要物化。这是「大 block / 块聚合」的可实现形态（物理合并不可能，因为内部有真分支）。

## 读数（2026-12-01 · mac arm64 · `663ac67` · `split8-O2-lto-abi` · 只读 IR 普查）

分母 = `%st` store 188,029 + load 174,378 = **362,407**。

| 档 | 减少的访问 | 占比 |
|---|---:|---:|
| 现状（阶段 1 dead-skip，实现实测） | 4,014 | 2.13% |
| 严格档（只删「值已在 region 内必然定义」的 load） | **50,223** | **13.86%** |
| hoist 档（region 入口一次 load + SSA） | 63,069 | 17.40% |
| 天花板（35,222 个 case 全当不存在） | 106,705 | 29.44% |

按通道拆（严格档）：**store −16,327（8.68%）· load −46,742（26.80%）** ⇒ 收益几乎全在 load 侧。
**region 出口不新增物化**（模型）：25,401 条出口边上「离开时仍 live」的槽 Σ=188,607，基线在同一批边只写了 20,747 ⇒ 逃逸值本来就地保留。

## 结构发现（决定要不要做的依据）

- **entry 不挡覆盖率，只把 region 切碎**：guest 块 **74,233 / 74,502 = 99.64%** 落在某个 region 里，被 entry 挡掉的 guest 块 = **0**。
- region 有 **41,222** 个：平均 1.80 块 / p50=1 / p90=3 / p99=13 / max=198；header 里 35,222 个就是 case 入口。
- 内部边 **95,174**（单前驱 63,335 / join 31,839）⇒ **phi 只覆盖 28%**，不是主要成本。
- 内部边「消失的 store」上界 35,592（11,693 / 23,899）；load 原始 60,724，扣掉 hoist 新增 13,982 后净 46,742。
- **收窄 entry 集没用**：35,222 个 case = call-resume(push) 15,612 + unit-root 10,980 + call-resume(cmp) 8,620 + 其它 10；
  只留根 + 静态 ret 目标会让 **39% 的块不可达**（它们唯一的进路就是 call-resume）⇒ 47% 是 **dispatcher 契约**，不是分析过近似。

## 任务（分两级落，先 A 后 B）

- **A. 单前驱链不切断 —— 实测收敛为「只做 load 侧」**（无 phi）：目标块非 entry 且**guest 级**前驱只有 P ⇒ P 出口照发 flush、
  Q 入口改成从 P 的快照 seed（省 load）。**store 侧一条都不动**。
  ★ 为什么不是"前驱唯一后继就跳 flush"：`flushFree(P)` 要求 Q 单前驱 ⇒ 39,461 个唯一后继块里 **62.6% 的唯一后继是派发入口、
  34.8% 是 join**，两者都是语义必需 deny ⇒ 只剩 **48 块 / 49 store**（实测）。契约原 Gate 的 store ≥2,700 与它自己的判据不自洽，已改判。
  ★ 结构性前提（实现时抓到的真 bug）：**内联子块（`x87p_*`/`s7_*`/`dv_*`/`st_*`/`cx_*`/`sse_*`）的 `br` 是所属 guest 块的出口**
  （全量 **21,916 条内联子块→guest 块边**）⇒ pred/succ 必须先归一化到 guest 块再判 `cacheFree`。
- **B. join 用 phi**：目标块非 entry、多前驱 ⇒ 每槽一个 `phi`；join 处不再从 `%st` 读。**store 侧的收益全在这一级**。
- **C. region 出口**：call / ret / 跨单元 / 间接控制流一律全量或按 live_out；**不碰** `ret i32` 的 ABI 契约。
- opt-in 开关（缺省 OFF）；OFF 时 8 份 `.ll` 逐字节不变；A 与 B 各自一个子开关，便于分别 A/B。

## 判据 / 守卫

- 语义：`exit` / `frames` / `stop @ EA` / arena 三元组 / `table misses` 逐位同；`lift-ops-diff` / AOT 语义用例绿。
- 指纹：slow-frame ④ `insns` 极差 ≤0.01%（基线实测 0.00024%，见 `repo:docs/03-emulator/aot-gpr-ssa-evaluation.md` §3）。
- 形状：`%st` load 静态计数下降（A 档 ≥? / B 档 ≥?，实现前先跑统计开关定档）、`__text` 下降、`[x19]` 槽访问下降。
- **先红后绿**：夹具必须能在改动前红（按**槽集合**断言，⛔ 不断言总数）；`mutate-check` 若干条点名"phi 漏一条前驱 / 单前驱判据写反"。
- 保守边界：entry / switch case / 间接控制流 / SEH / shim 续延 / `lift_one` **一律不参与**（沿用阶段 1 的 11 条否定清单）。

## 未做 / 不在本单

- 不做跨 component 的状态传递（region 边界仍是 `%st`）。
- 不做 `noalias` / alias.scope（→ 阶段 3）。
- ⛔ 不按 EA 特判；⛔ 不用「本机墙钟变快」当 Gate（本机 <5% 不可分辨）。
- 不做「所有块都不清缓存」的全局改动。
