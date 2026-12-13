# AOT v13 S0 前置 · 让 call resume 在 component 外的根能进 D 体（热 shim 站点的前提）

- id: REQ-01M9R8E746D8MJPTZY00TDRZ7P
- type: req
- status: done
- parent: REQ-01M9R2K0TRR800XA2K0HMDYM10
- done_reason: S0 达成：让 call resume 在分量外的根能进 D 体。读数：specialized 26 根 20/6→24/2、50 根 39/11→45/5、28 根 20/8→26/2（S0 的 28 根集是 r-g26-plus-434FA0-FB2.txt，不是 r-g28.txt —— 用错会假红）；26/50 根指纹不变；wsprintfA 热站点进 D 体 ⇒ shim-shell=3417=354+3063、esp-bad=0；OFF 12/12；具名用例 4/4。独立复审：无静默跑错缺陷，三条对抗实验（删 st_gep_ 清空 ⇒ 支配性错误、分量外改回 br ⇒ use of undefined value、resumeDispatchable 恒假 ⇒ skip 点名）都按预期并逐字节还原。提交 230bc1e3。

## 背景（S2 的实测发现，2026-12-14）

S2 的候选表证明：本 PE **没有任何 `Conv::Cdecl` 槽**（所有 `add`/`addStub`/`addRuntime` 都是 `Stdcall`，
唯一非 stdcall 是 `wsprintfA` 的 `Varargs`）。`wsprintfA`（varargs = 机械 cdecl，`cleanup = 4`，
写 `lpOut`）是唯一形状合适的候选，但：

- 它的 **D 体站点是冷的**：boot-240 里 3077 次调用**全部**来自**旧 ABI body**（`0x434FB2`，3063 次）；
- 要让热调用者进 D 体，生成器的静态判据直接 skip：
  `proto-dabi v1: dispatched call resume 0x434FB2 is outside the component @ 0x434FA0`
  （`0x434FA0` / `0x434FB2` 都 skip）。
- 同一条 skip 也挡着 hot 集合里的其它根 ⇒ **S2 / S3 / S4 的"热站点"判据都卡在这里**。

## 做什么

把"**被调用的 resume 在 component 外**"这个 skip 变成可发射的形状（设计单 §13.3.3 的落地）：
站点处把"resume 不在本分量"当成**一次真调用 + 返回点在外**处理（而不是拒绝整个根）。

## 判据

1. `0x434FA0` / `0x434FB2` 不再被 skip（`proto-dabi: specialized` 覆盖到它们）；
2. 26 / 50 根指纹不变（`stopped @ 00498AE4` / frames 240 / arena `108595152/108595152/21`）；
3. 迁 `wsprintfA` 之后它在 boot-240 里的 `shim-shell` **≥ 3000**（热站点的证明），`esp-bad=0`；
4. OFF 默认档 12/12。

## 不在本单

- S2 的"目标内存逐字节对照"仍在 S2；本单只负责"让热站点能进 D 体"。
