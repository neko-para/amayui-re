# 🐞S3 插件 module 求值没有预算（op_limit / cpu_deadline 全 0）⇒ 顶层死循环卡死在装载期

- id: REQ-01M8S9QVBJMZKH91JCPTYWWWJN
- type: bug
- status: done
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- verify: apps/emulator-lift/tests/plugin_runtime.cpp#plugin/module-load-budget
- repro: apps/emulator-lift/src/ui/script_quickjs.cpp#evalPluginModule
- severity: S3
- tags: [emulator-lift, plugin, safety]

## 一句话

插件 module 求值**没有预算**时，一个顶层 `while(true){}` 会让进程卡死在装载期（`--time-limit` 也救不了，
因为它在 `run()` 里才查）。修后每个 entry 的 module 求值有独立预算：**2 s 墙钟 + 1 亿条字节码**；
超了 ⇒ 装载失败并点名 entry，整体 exit 2。

## 证据（2026-12-02；修后位置）

- `apps/emulator-lift/src/ui/script_quickjs.cpp#evalPluginModule`：`JS_Eval(COMPILE_ONLY)` → `JS_ResolveModule`
  → `JS_EvalFunction` → drain → promise 检查。
- 中断回调（`interruptHandler`）只在 `deadline_ns` / `cpu_deadline_ns` / `op_limit` 非 0 时中断；
  修前 module 求值三者全 0 ⇒ 永不中断。
- 回调预算的真源仍是 `runtime/budget.h`（2 ms / 100k，`start` 也在其中）；module 档**不复用**它。

## 修法（已落地）

- `ModuleEvalBudget`（RAII）在 `evalPluginModule` 入口 arm、成功/失败都恢复
  `deadline_ns / cpu_deadline_ns / op_limit / ops / overran / paused_ns`；`cpu_deadline_ns = 0`，
  避免与回调的 CPU 钟混淆。
- 常量：`kModuleLoadDeadlineNs = 2 s`、`kModuleLoadOpLimit = 1 亿`；数字写死，⛔ 不做 per-plugin / env / CLI 旋钮。
- `JS_ResolveModule` 之后与 drain/promise 之后各一个**显式墙钟检查点**（QJS 解析阶段不轮询中断）。
- 失败只在 `overran` / 检查点命中时贴 `module 求值超出预算`，并带 entry 路径；插件自己的异常不误标。

## 判据

- `plugin/module-load-budget`：顶层 `for(;;)` 夹具在**有限墙钟内**装载失败，err 同时含 entry 名与
  `module 求值超出预算`，且不是"没有调用 registerPlugin"。
- `plugin/module-load-big-table`：20 万条正常建表必须装载成功（预算别太紧）。
- 变异：module 的 op_limit 退回回调档（100k）⇒ big-table 红。

## 未做

- 不在本单扩展 `start` / `render` 的预算（`start` 已在回调 2 ms 档；render 是 20 ms 档）。
- 不把预算做成 per-plugin / 配置面；`describe` 若将来要更短窗口，另开裁决。
