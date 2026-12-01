# 🐞S3 插件 module 求值没有预算（op_limit / cpu_deadline 全 0）⇒ 顶层死循环卡死在装载期

- id: REQ-01M8S9QVBJMZKH91JCPTYWWWJN
- type: bug
- status: open
- parent: REQ-01M8S8DVJKQJ788FXRYWHKJY2S
- repro: apps/emulator-lift/src/ui/script_quickjs.cpp#evalPluginModule
- severity: S3
- tags: [emulator-lift, plugin, safety]

## 一句话

插件 module 求值**没有任何预算**：`evalPluginModule` 直接 `JS_Eval(... MODULE)`，
而中断回调里的 `op_limit` / `cpu_deadline_ns` 是**每次插件回调前**才设的（缺省 0）。
⇒ 一个插件模块**顶层**的死循环（或巨型展平）会让进程卡在装载期，**没有任何超时、没有报错**。
在"配置界面要在装载期跑一遍插件拿 schema"之后，这条从"开发期卡住"升级成"**玩家双击后卡死在配置界面之前**"。

## 证据（2026-12-02）

- `apps/emulator-lift/src/ui/script_quickjs.cpp#evalPluginModule`（`:6663`）：`JS_Eval(..., JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY)` 后再求值；**不设** `impl.op_limit` / `impl.cpu_deadline_ns`。
- 中断回调（`:511`/`:524`）只在 `cpu_deadline_ns != 0` / `op_limit != 0` 时才中断 ⇒ 两者为 0 = **永不中断**。
- 预算字段的语义：`cpu_deadline_ns` = 插件**回调**的 2 ms（`:334`）；`op_limit`（`:344`）以"中断次数 × 10000"计。
- 出处：`docs/03-emulator/plugin-schema.md`（风险 ①）。

## 修法（未做）

给 **module 求值**也设一份预算（比回调宽：例如 op_limit = 若干百万 + 墙钟上限），超了 ⇒ 装载失败并**点名是哪个插件**；
⛔ 不要复用回调的 2 ms（module 顶层 legitimately 要建表）。
判据：一个顶层 `while(true){}` 的夹具插件必须在**有限墙钟内**以"装载失败"退出，而不是挂住。

## 未做

- 不确定是否也给"正常启动"的 `start` 设预算（`start` 现在也不受回调预算约束）—— 那是另一条口径，本单只收 module 求值。
