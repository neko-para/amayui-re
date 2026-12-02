# 宿主事件泵的落点与 A/B 读数（消息泵 + UI 硬闸，不涉线程）

> 需求：`REQ-01M8VEKNFFZZVD3T683E6Z495D`（只兑现设计 v2 的 §4 消息泵 + §2.6 UI 硬闸）。
> 口径（泵点 / 响应上界 / `--assert-guest-token` 不在 AOT）在 `design-notes.md` 的 `L3-host-pump-01`；
> 合同边界见 `contracts-win32.md` 的 L1-MSG-07。
> ⚠ 下面是**当时的**读数（命令 + 日期 + 平台 + 二进制），不是"现在有多快"的断言。

## 0. 快照

| 项 | A（基线） | B（改动后） |
|---|---|---|
| 平台 / 构建 | macOS arm64 · RelWithDebInfo · `LIFT_INSTRUMENT=ON` · `LIFT_AOT_LTO=ON` · `LIFT_AOT_SPLIT=8` | 同左 |
| 二进制 | `.tmp/winmm-pump-gate/bin-a/emulator-lift-aot` | `apps/emulator-lift/out/emulator-lift-aot`（副本 `.tmp/winmm-pump-gate/bin-b/…`） |
| sha256 | `54870cc29a62dbd4250b18ed19b966dbd9dbc9be76a697b3a66a49d529a5e0f7` | `1e10427166e3d9682ee2d8bc363678d805025667073ed892f99cf4328ae9238c` |
| HEAD | `4e6f130` + 改动前工作树 | `4e6f130` + 本改动（17 改 / 5 新） |
| 日期 | 2026-12-02 22:40–22:52（Asia/Shanghai） | 同左 |

★ **A 与 B 的 sha 不能当"重建过"的判据**：本仓同源码重建后 sha 也会变（LTO 链接 / 归档顺序）。
这里只记录"这两个文件是那两次 A/B 实际执行的二进制"。

## 1. 跑法（3 对交错，独占机器）

```bash
cd /Users/nekosu/Documents/Projects/amayui-re
node .tmp/winmm-pump-gate/ab.mjs \
  --a .tmp/winmm-pump-gate/bin-a/emulator-lift-aot \
  --b .tmp/winmm-pump-gate/bin-b/emulator-lift-aot --pairs 3
```

- 顺序 = **A1 B1 · B2 A2 · A3 B3**（每对按 A/B/B/A 展开；FELLOW 与 REIGN 各自 3 对）。
- 每次跑前 `scripts/clean-appdata.sh <本次私有 appdata>`；不就地写 `saves/`。
- 计时档 = `--log-level warn`（默认）+ `--profile --profile-slow-frames 1000`；**指纹档**另跑
  `--log-level info`（见 §3）。
- FELLOW：`--present window --present-hidden --skip-logo --audio off --time-limit 300
  --plugin scripts/plugins/routes/scenario-fellow-switch.ts`。
- REIGN：`--present window --present-hidden --skip-logo --audio off --time-limit 180 --control-root <dir>
  --profile --profile-slow-frames 1000` + `scripts/reign-move-profile.mjs`（两步，见 `perf-reign-move.md` §2）。
- 机器独占：A/B 期间没有第二个 emulator / 构建 / 变异自检；分析 agent 已停止。
- 原始结果：`.tmp/winmm-pump-gate/ab-results.jsonl`（逐跑）· `.tmp/winmm-pump-gate/ab-summary.json`（中位与 Δ）·
  `.tmp/winmm-pump-gate/fellow-*.log` / `reign-*.log`（`.tmp/` 不入库；命令与二进制 sha 已写在上面）。

## 2. 读数

### 2.1 FELLOW（6 个 profile 窗口的 `wall` 之和，ms）

| 对 | A | B |
|---|---|---|
| 1 | 2214.476 | 1731.905 / 1742.375 |
| 2 | 2210.357 / 2220.550 | 1742.846 / 1725.142 |
| 3 | 2231.167 / 2264.491 | 1734.179 / 1759.122 |
| **中位** | **2217.513** | **1738.277** |
| 变化 | — | **−21.61%** |

单窗口（B 的 6 个窗口逐项）：约 285–306 ms；A 约 362–405 ms。A 的窗口在 3 对里稳定在 2.21–2.26 s 总和，
B 稳定在 1.73–1.76 s ⇒ 不是单次抖动。

### 2.2 REIGN（④「移動」/⑤「放下」两个动作帧，取两帧中位，ms）

| 对 | A | B |
|---|---|---|
| 1 | 469.567 / 452.990 | 300.285 / 295.659 |
| 2 | 466.125 / 448.406 | 301.748 / 296.169 |
| 3 | 478.148 / 460.625 | 299.982 / 300.513 |
| **中位** | **463.375** | **300.134** |
| 变化 | — | **−35.23%** |

- 动作帧的 guest 指令数（insns 差）A ≈ 280.86 M / 314–315 M，B ≈ 280.86 M / 316 M；
  `insns` 的 0.4% 级差异来自驱动的固定 `wait()` 落点（**不作判据**）。
- REIGN 另有载入段的 1.30 G insns 帧：A 1448–1499 ms、B 1019 ms（同一改动也把它带快了；
  不在 ④/⑤ 判据里，只记录）。

## 3. 指纹（必须不变项）

| 项 | FELLOW A | FELLOW B | REIGN A | REIGN B |
|---|---|---|---|---|
| exit | 0 | 0 | 0 | 0 |
| stop 名 | `plugin-exit` | `plugin-exit` | `stopped`（`control: quit`） | `stopped`（`control: quit`） |
| stop eip | `004209D4` | `004209D4` | `004205CD`（单次） | `004771D0`（单次） |
| `table` | entries=35222 · misses=0 | entries=35222 · misses=0 | entries=35222 · misses=0 | entries=35222 · misses=0 |
| `region` | in_use=76091504 · peak=120144696 · surfaces=33 | 同左 | in_use=61992536 · peak=119683880 · surfaces=38 | 同左 |
| `token` | violations=0 · max-concurrent=1（计时档） | 同左 | violations=0 · max-concurrent=1 | 同左 |
| `frames` | 102（info 档） | 103（info 档） | 535（info 档） | 588（info 档） |

★ REIGN 的 `stop eip` 在**同一档 A 的多次跑里也会变**（Timer/quit 是控制层异步到达的）⇒ 它不是稳定指纹；
稳定的是 `stop` 名 + `exit` + `table entries/misses` + `region` 三元组 + `token`。
FELLOW 的 `stop eip` 稳定（`plugin-exit` 由 guest 在固定位置发起）。
★ `frames` 属于设计 §7.1 的"允许记录"栏（受日志 I/O / 墙钟影响）；上表只用于对照，不作 bug 判据。

## 4. 怎么解释（为什么是这两块带来的）

- A 的 AOT 块边界泵每 4096 guest 指令调一次 `presenter_.pumpHostEvents()`（并读一次 `stopRequested()`）。
  FELLOW 一个切换窗口 4.3e8 条指令 ⇒ 约 10 万次泵；REIGN 的 ④/⑤ 帧 2.8–3.1e8 条 ⇒ 约 7 万次/帧。
- B 把这笔钱换成：每次 Present（既有）+ 空队列 Peek/Wait 的**限频**泵（`wait_ms=0`，4 ms 占位）
  + Get 的阻塞泵（`wait_ms=5`）。REIGN 的 ④/⑤ 帧里 Peek 约 3.2e5 次，但实际 SDL 泵只有毫秒级限频后的少数几次。
- UI 硬闸在 Peek 热路径上只多一次 owner 线程比较（与既有 `pumpTimers` / `peekMatching` 的
  `checkMainThread` 同形）；上表的净收益已经把它包含在内。
- ⛔ `profile` 的 `boundary` 份额只是归因（A 的 FELLOW 窗口 25.3–26.9%），**不进任何判据**。

## 5. 没有证明 / 待核

- **4 ms 限频阈值**仍是占位：本轮无"Peek 调用数 vs SDL 泵次数"的独立计数读数；守卫只断言 `wait_ms==0`。
- **窗口可见时的关窗 / ESC 响应上界**没有做端到端 A/B（本 A/B 用 `--present-hidden`）；上界口径见
  `L3-host-pump-01`，设计 §4.2 已接受。
- **winmm 那一臂**没有消费者（第二 guest 线程未落地）⇒ UI 闸的"winmm 列"生产可达性 = 0；
  本轮的守卫证明的是"非 owner、非 feeder 上下文会被停"。
- `AotRunResult::host_stop_reason` 的端到端与 B 类 feeder Degrade 仍无专门测试（合同已登记）。
