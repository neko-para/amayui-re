# 🐞S3 场景插件无法显式停机：~15 s 的场景每次拖到 --time-limit（100 s+）

- id: REQ-01M8RX64YXFMEWBTW4FQ5PVD1A
- type: bug
- status: open
- parent: REQ-01M8FP9GQBMA7K6JBTQ4YZZ6JB
- repro: apps/emulator-lift/src/plugin/plugin_host.cpp#PluginHost::finish
- severity: S3
- tags: [emulator-lift, plugin, tooling]

## 一句话

场景插件没有**显式停机**能力：`t.finish(code, reason)` 只记录、不置停，于是"跑完了"的场景仍然一路跑到 `--time-limit`，
把 ~15 s 的场景拖成 100 s+。

## 症状（实测）

- 用 `--plugin <scenario.ts>` 跑一个 ~15 s 能走完的场景，实际每次都要等 `--time-limit`（`--time-limit 40` ⇒ 40 s；
  FELLOW 6 窗用 `--time-limit 180` ⇒ 180 s）。REIGN 场景本体 `t_ms≈11,606`，窗口墙钟 ~600 ms/窗。
- 机制（`apps/emulator-lift/src/plugin/plugin_host.cpp`）：
  - `finish(exit_code, reason)`（`:681`）**只**置 `finished_` / `finish_code_` / `finish_reason_` + `releaseRunHooks()`；
    注释写明 R3「不改进程 exit」⇒ **也不停机**；
  - `quit(reason)`（`:691`）才写 `*stop_flag_ = true` 并 `report("quit", …)`。
  - ⇒ 只要场景脚本用 `t.finish(0)` 表达"我跑完了"，运行就会继续到时间上限。

## 影响（不用墙钟也能量）

- 每次场景运行的**浪费 = time-limit − 场景本体**：REIGN 约 **28 s/跑**、FELLOW 约 **170 s/跑**；
  本轮 region/传染的 A/B 一共跑了 ~30 次场景 ⇒ 累计浪费 1 小时级。
- 它还让"每跑一次"的成本变得与场景无关，长程任务里很难压测次。
- ⛔ 不是 guest 语义问题：改的是控制面（插件 → 宿主停机），不影响任何 guest 可见状态。

## 要做什么（设计已另派，见 `.tmp/plugin-exit/design.md`）

- 选一种形状：`finish` 顺带停机 / 新增 `t.exit(code, reason)` / 只改文档教人用 `t.quit`；
- 停机原因要与 `quit` 分开（汇总行能区分"场景自己跑完"与"time-limit 截断"）；
- 与 `--user-run` / `--time-limit` / `--max-frames` 的优先级要写死。

## 判据 / 守卫

- 不用墙钟：插件在第 N 帧调退出 ⇒ 进程在 `--time-limit`/`--max-frames` **之前**停，`stop` 行点名新原因、退出码符合预期。
- 改动前红（今天会跑到 time-limit）；`mutate-check` 一条点名"停机标志没置"。
- 现有 CTest / 场景脚本里依赖"跑到 time-limit"的断言要逐条点名并改（或证明不受影响）。

## 未做

- 不改 guest 语义；不动插件日志 100 行上限；不动 `--user-run` 锁。
