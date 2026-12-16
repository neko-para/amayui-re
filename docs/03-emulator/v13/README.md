# v13 / D-ABI 工作稿（`.tmp` 入库件）

本目录是 2026-12-14 AOT "shim = 真调用"（v13）这一线**设计 / 审计 / 读数的原始工作稿**：
原先在 gitignored 的 `.tmp/<topic>/` 里，按用户 2026-12-14 的要求**入库**以便离机保存与 review。
文件名与 `.tmp` 下的原目录一一对应（`docs/03-emulator/v13/<topic>/<file>` ⇔ `.tmp/<topic>/<file>`）。

> **不是状态表**。进度真源 = `pnpm tools requirements plan`；设计真源 = `aot-function-abi-design.md` §13；
> 这里的读数/裁决是**当时的记录**，与后来的提交冲突时以代码与 `git log` 为准。

## 怎么查

| 想知道什么 | 看哪份 |
|---|---|
| v13 的实现现状 / 最新读数 / 未决 | `../aot-function-abi-design.md` §13（含 §12 第 7 条的轮次日志）· 需求单 `REQ-01M9R2K0TRR800XA2K0HMDYM10` |
| 设计/解释链（du-call / tail / unsplit / computed-jump） | 下列各 `design.md` |
| 每次实现/验证的读数与守卫变异红 | 各 `report*.md`、`*mutation*` / `guard-*red*.txt` |
| 静默窗口的 A/B 读数 | `measure/report.md`、`measure2/report.md` |

## 目录

| 目录 | 是什么 |
|---|---|
| `v13-s4b/plan.md` | S4b 遗留项的计划（③ `popSyncFrame`、④ `cs_lost`、⑤ status 3 边界）与 S4b 取证底稿 |
| `v13-full/` | 全闭包 rollout（3,376 根）的计划与 M1–M3 实施报告 |
| `du-bridge/plan.md` | D→U 真实调用的前置调查（bridge 形态、live-out 通道） |
| `ebx-zero/plan.md` | 全闭包 M3 崩溃归因（`ebx`/`edx` 陈旧值的派发环证据；后续定为 rep/root-phi 两修） |
| `disp-diag/report.md` | 派发环诊断（`AMAYUI_DISPATCH_RING`、guest-fault 快照）的读数 |
| `m4/ring.md`、`m4/ring2.md` | M4 归因时用派发环取证的记录（两次） |
| `ea419261/plan.md` | `decode-error @ 0x00419261` 的归因（不是闭包缺口；guest 状态被写坏；不可复现） |
| `rep-fix/report.md` | rep 快路径寄存器往返修复（`320ea479`） |
| `root-phi/report.md` | D 体根块自环缺 proto phi 的修复（`ad3934f7`） |
| `ud-gate/report.md` | U in-frame→D root 的 gate（`9edc7aef`）与其成本读数 |
| `k1-impl/report.md` | shim `take_control` 清理字节（K1 popped_bytes）实现 |
| `ledger-fix/report.md` | `make-rep-pe.mjs` 触发 ledger 守卫的修复（`cf4f492f`） |
| `gate-reds/report.md` | 两处基线门禁红（`cmake-test-entry` 例外表 / `lift-abi-shape`）的修复 |
| `gate-reds/report-20261215.md` | 2026-12-15 两条既有 `pnpm test` 红（CMake 打印字面量 ASCII / `src/plugin` 12 个文件进 `CORE_FILES`）的修复 |
| `lookup-gap/plan.md` | 剩余 1.16M 额外 `table lookups` 的精确账与下一批（D 体非局部出口） |
| `du-call/` | **D→U 真调用**（`@lift_call_guest`，`8b1723a3`）的设计与实现报告 |
| `tail/` | D 体跨分量 `jmp`/`jcc`/fallthrough 尾转（S1–S3）的设计、报告与守卫变异红原文 |
| `unsplit/` | **闭包 root 不切碎 guest 函数**（3,376 → 1,332 根）的设计与报告 |
| `cjmp/` | **D-ABI computed jump**（A：间接 jmp→动态 HANDOFF；B：D 体跳表 devirt）的设计、报告与守卫变异红原文 |
| `cb-migration/plan.md` | 宿主→guest 回调旧路生产者（12 处）迁到 `@lift_call_guest_sync` 的逐处审计 |
| `measure/`、`measure2/` | 全闭包 ON vs OFF 的 A/B 与结构计数（两轮；`measure2` 含 D→U 之后） |
| `on-harness/` | macOS 上的迭代工具（`iterate.sh` / `roots.sh` / `st-abi.mjs`）与它们的 plan；用法见脚本头注释 |
| `wndproc/` | **C1 / `0x4B92F0`（WndProc）的 S5 站点**：普查（analysis）、30 个安全 shim 槽入 `shimShellMigrated` 的设计复审、实现与变更复审 |
| `split8/` | **全闭包 split=8 修复**（空份 `-`、support header/definitions、跨份 declare、LPT 分桶）：设计 / 复审 / 实现 / 变更复审 + 关键日志（`logs/`） |
| `s4b/` | **S4b WndProc 家族同步调用**（CreateWindowExA/DestroyWindow/ShowWindow/UpdateWindow/SendMessageA）+ 发射器 C2 + 6 槽入壳：设计 / 复审 / 实现 / 变更复审（含变异红）/ 剩余生产者分析 / fs/gs 设计 + 关键日志（`logs/`、`change-review/`、`fsgs-analysis/`） |
| `u1-fsgs/` | **U1 D-ABI `fs:`/`gs:` 实现**（`0x45EAC0` 进入 D 入口；split=8 实测后固定上限 22 MiB）：设计复审 / 实现报告 / 独立变更复审（含两处变异红）/ 关键日志（设计在 `s4b/fsgs-design.md`） |
| `u2-font/` | **U2 font `EnumFontFamiliesExA` 同步迁移**（`0x45EAC0` 经 D 入口）：设计 / 设计复审 / 实现报告 / 独立变更复审（含两处变异红）/ 关键日志（boot `sync-call=18/18/0`、SAVE10 `60/60/0`） |
| `sync-seh/` | **sync 回调内 SEH / 嵌套 sync 帧保留**：设计 / 设计复审 / 实现报告 / 独立变更复审（4 处变异红）/ 日志（`62aa5dcc`；用户已接受显式差异：SEH 后回哨兵命名停，不恢复旧 resume 续延；boot/SAVE 指纹不变） |
| `cb-target/` | **剩余回调 EA 的目标态入口**：只读设计 + 独立复审（GO-with-fixes；Route C 全分区 D 化；T0 全分量探针已实现并读数入库：`t0.md`；C1/C2/C3 尚未实施；4 U 例外 / entry 缩表纳入 / soft-root 暂缓 / 诊断保留已获用户同意） |
| `c1-entry/` | **C1 目标入口模型**（`@lift_d_<root>` host entry、entry 缩表、非 root entry 内化、4 U 例外）：设计 + 独立复审（GO-with-fixes）；C1a 审计（`c1a.md`，N0=76 / promotion 不动点 83；`415773cf`）；**C1b 工作稿**（计划/复审、C1b-1、C1b-2+3 实现报告与交接、关键日志）在 `c1-entry/c1b/`。C1b-2+3 实现状态与本轮待裁决项见 `c1b/handoff.md` 与 `CTX.md` |

## 怎么改

⛔ 不在这里手工补读数（那是需求单 / 设计文档的事）；本目录只接收"新的工作稿入库"时按原 `.tmp` 主题追加。
