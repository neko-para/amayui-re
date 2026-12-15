# T0 · 全分量 D 覆盖探针（Route C 前置测量）

- id: REQ-01M9XJXHENR046WZCJRR68VP2V
- type: req
- status: done
- parent: REQ-01M9TJXABC4XETHZWK6X9H229J
- done_reason: 只读诊断测量完成；探针 --proto-dabi-probe 复用现有 per-root probe，默认输出字节一致；sanity 1003/329 与全分量 6839/1492、49 回调 EA 33/16、entry 34,161/25,830/5,311/max 242 均已入库；无产品语义守卫（T0 是读数，不是产品行为）
- tags: [emulator-lift, aot, measurement]

## 收什么

T0：在**当前生成器组件**上做只读 D-ABI 覆盖探测（不改 `aot/closure.txt`、产品选择、默认产物或 ABI）。探针 CLI：`--proto-dabi-probe`（无 `--proto-dabi` / `--proto-dabi-file` 时默认探全部分量根；显式给选择集时探该子集）。实现提交 `694ddcc4`；报告与日志：`docs/03-emulator/v13/cb-target/t0.md`、`docs/03-emulator/v13/cb-target/logs/t0/`。

## 读数（2026-12-16）

- sanity（当前 1,332 closure roots）：`specialized=1003 skipped=329 of 1332`，`0x45EAC0` eligible，固定点 `rounds=2`；与 U1/U2 已知读数一致。
- 全分量（8,331 个 component roots）：**eligible=6,839 / skipped=1,492**；closure-root 分量 1,332（eligible 1,012 / skipped 320），非 closure-root 分量 6,999（eligible 5,827 / skipped 1,172）。选择扩张会翻转 11 个 closure-root 行（10 skip→eligible，`0x45EC60` eligible→skip），故全分量统计不是 329 的简单放大，<待核> 但属预期选择依赖。
- 全分量 skip 直方图：S5 call site 561 · x87 560 · guest atomic RMW 139 · div/idiv 107 · non-lock cmpxchg 43 · D-D canonical 35 · packed 32 · SSE 5 · direct-call resume 4 · host hook 2 · segment 2 · closure register value lost 1 · intrinsic 1 = 1,492。
- 51 个已知回调 EA 全是 component roots：2 个已 D eligible；剩余 49 个 = **33 eligible / 16 skipped**，16 个全是 S5 call site（locale `0x4F80E0`@`0x4F8124` 与 15 个 dshow EA）。逐 EA 表见 `docs/03-emulator/v13/cb-target/t0.md` §5。
- Entry 形状（未改）：**34,161 dispatch entries / 25,830 non-root entries / 5,311 multi-entry components / max 242（root `0x4B0833`）**。1 entry = `GenComponent::entries` 中的一个 EA；union = dispatch table。
- 4 个 U 例外：`0x41389A`/`0x513B90` 在本探针 D-eligible，`0x4BA6B0`/`0x4BA890` 仍因 host-hook 入口 skip。按用户/父级 2026-12-16 裁决，4 个均保留为显式 U 例外（不是探针结论）。
- 探针不发射 IR，未测目标形状的 `.ll` 大小 / split 预算 / 构建 / 指纹；默认输出 golden 字节一致性由实现报告记录（sha256 `C883C69F…`）。

## 已批准 scope（2026-12-16）

- 保留 4 个 U 函数为显式例外；entry 缩表纳入目标态 scope；soft-root 折叠暂缓（接受当前分量级模型）；保留诊断面（kind/miss 响亮停 / 点名 EA）。

## 未做

- C1 入口模型（非 root entry 去向、D host entry、entry 缩表）、C2 覆盖、C3 全 D 切换、final all-D IR 大小/构建/指纹；均待后续单元。
