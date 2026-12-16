# C2-misc · D 覆盖其余类（div/atomic/SSE/packed/segment/D-D/intrinsic/resume）

- id: REQ-01M9YK4RVHQM9H56X7976ZQF9W
- type: req
- status: open
- parent: REQ-01M9YK0T409YE03WTSVTEVYPXC
- tags: [emulator-lift, aot, coverage]

## 收什么

补齐除 x87 / S5 之外的 D 覆盖类：div/idiv、atomic RMW、non-lock cmpxchg、D-D canonical、MMX/SSE packed、SSE、segment、closure-register、intrinsic `_memcpy`、direct-call/data-range resume。每类只补通用 D 体能力或修过宽判据，⛔ 不按 EA 开特例。

## 现状（2026-12-16 T0 首失败口径；除 x87/S5）

- **369** = atomic 139 + div/idiv 107 + cmpxchg 43 + D-D canonical 35 + packed 32 + SSE 5 + direct-call resume 4 + segment 2 + closure-register 1 + intrinsic 1；host-hook 2 是已裁 U 例外，不做。
- 根因收敛：**4 个通用 D 体能力**（`%host → HostCtx.cpu` 状态访问、mid-block canonical spill/reload、D 形态 halt 出口、D 形态 no-return/data-range resume）+ **2 个门修正**（D-D canonical 过宽判据、intrinsic `_memcpy` D 根入口）。
- 首失败口径：修一类后根会落到下一类；验收看**最终 skip 集合**，不拿 369/1,490 当独立缺陷数。
- 只读设计：`.tmp/v13-c2/misc-analysis.md`（稍后入库）。

## 批次（依赖见右）

| 批 | 内容 | 覆盖上限 | 依赖 |
|---|---|---:|---|
| C2-1 | D 状态访问底座（按需 `%cpu` prelude）+ segment/packed 去门 | 34 | 与 x87 共享 prelude/flag，由同一 owner 先落 |
| C2-2 | D mid-block canonical spill/reload（cmpxchg + closure 1；含 latent shift/shld 门） | 44 | 无（C2-3/5 依赖它） |
| C2-3 | D halt 出口 + div/idiv | 107 | C2-2 |
| C2-4 | atomic RMW | 139 | C2-1 + C2-3 |
| C2-5 | SSE（状态 + 对齐 halt + invalidate） | 5 | C2-1 + C2-2 + C2-3 |
| C2-6 | D-D canonical 判据修正 | 35 | 建议 C2-2 后；与 C1b 的 `emitProtoCall` 改动协调 |
| C2-7 | intrinsic `_memcpy` D 根入口 | 1 | 无（rebase 到 C1b 的 host entry 命名） |
| C2-8 | direct-call/data-range resume | 4 | **C1b** resume 模型 + **S5** 目标 D 化 |

顺序：C2-1 → C2-2 → C2-3 → C2-4 → C2-5 → C2-6 → C2-7 → C2-8（C2-6 可交错）。

## 父级已确认的工程边界

- D-D canonical 判据从“零 canonical touch”改为“live-in 非 stale / 已 restore”；未 spill 的 `closure register value lost` / `live-out value lost` / 生成期 fail 保留。
- D halt 只开 closure D 体；单根 D 原型保留门。
- 新 D halt 复用现有 `emitProtoStop` / `@lift_proto_stop` 口径与 fault_commit 顺序，不另起第二套。
- data-range resume 只对 Explorer 标记的 data-range EA 放宽；非 data-range 的不可派发 resume 仍生成期 fail；`GenStructure` 新信号与 C1b 一起审。
- `%cpu` prelude **按需**发（一个共享 flag/helper，与 x87 同一套；`storeMemAt` 的 `@lift_note_write(ptr %cpu)` 也纳入），不无条件加到所有 D 体。
- 22 MiB：每批实测；超限停下交用户裁决。

## 判据

- 每批：对应 skip 原因桶归零（不等于根 eligible）；最终全分量 D 目标 skip 集合为空（只剩 2 个 U-hook 政策例外，或按例外扣除）；`eligible+skipped==requested`、无 WARNING、无静默丢行。
- 新增具名合成夹具（按批 `proto-c2-state-lifted` / `proto-c2-midblock-lifted` / `proto-c2-halt-lifted` / `proto-c2-atomic-lifted` / `proto-c2-dcall-lifted` / `proto-c2-intrinsic-lifted` / `proto-c2-noreturn-lifted`）；改动前红、改动后绿；源码形状守卫与 `dabi-fsgs` 的段门/文案由**一个 owner** 同步更新，不各自改一次。
- 不写当前计数进 test；默认不加 mutation 条目（C3 后若满足 §5.3 三问再议）；不跑全量 ctest / A/B。

## 不做

- 不把 host-hook 2 根 D 化；不改 4 U 例外 / closure / 回调选择清单 / 快速路径；不把“跳过的是 CRT”当不做的理由。
