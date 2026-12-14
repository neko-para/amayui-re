# 🐞S3 tools/test/lift-abi-shape.test.mjs 基线 2 条红（kLiftHalt 3 处 / h.cpu 判空被算成纯指针判空）

- id: REQ-01M9SRSGSKGHVAFZGDDV0GTJV5
- type: bug
- status: done
- parent: REQ-01M7JHSFB2SSBBNSJ82YDED8M1
- verify: tools/test/lift-abi-shape.test.mjs#纯指针 null 分支片段
- repro: tools/test/lift-abi-shape.test.mjs#纯指针 null 分支片段
- severity: S3
- tags: [tools, guard]

## 症状

`node --test tools/test/lift-abi-shape.test.mjs` **2 条红**（2026-12-14 · HEAD `ebe3bced`，**基线就红**：
把 `lift_abi.cpp` 换回 `ebe3bced^` 同样 2 条红，与当轮改动无关）：

```
✖ null 路径的两种响亮停只剩 lift_stop 自己的 2 处 _Exit(4)
  ⇒ ::kLiftHalt 应恰好 2 处（都是 running ? … : …），实际 3 处
✖ 纯指针 null 分支片段 0 处（只留语义检查 / 定义 / assert 实参）
  ⇒ 纯指针 null 片段又长回来了："cpu == nullptr"（2 处）
```

## 两处红的实际来源（`apps/emulator-lift/src/aot/lift_abi.cpp`）

1. **`::kLiftHalt` 第 3 处**是 `protoStepOnce` 里的**比较**（`next != ::kLiftHalt && next != kProtoNotDispatched …`），
   不是"诊断层置停 + 返回 kLiftHalt"的出口。守卫的意图（`lift_abi-shape.test.mjs` 头注释）是
   "**只剩两个生成物停机出口**"，而它已另有 `exitSites` 一条断言（`return cpu.running ? … : ::kLiftHalt` = 2）。
   ⇒ 是**判据的形式**比意图窄，不是代码退化。
2. **`cpu == nullptr` 两处**是 `h.cpu == nullptr`（`HostCtx` 字段，同步调用接缝里的防御性检查），
   守卫的片段表命中的是子串 `cpu == nullptr` ⇒ 把 `h.cpu` 也算成"纯指针判空"。
   ⇒ 同样**判据**没区分"入口 `cpu_ptr` 契约"与"宿主状态字段"。

## 处置（二选一，⛔ 不许直接放宽成 0 处）

- **(a) 精化判据（倾向）**：
  · `kLiftHalt`：把"出现次数 = 2"改成"**作为返回值**的出现次数 = 2"（保留 / 加强 `exitSites` 那条），
    比较/哨兵判据不计；注释写明"为什么不数比较"。
  · `cpu == nullptr`：片段改成词界匹配（`\bcpu == nullptr`）或显式排除 `h.cpu` / `->cpu`，并写明
    "`HostCtx::cpu` 是宿主状态字段，不在入口 `cpu_ptr` 契约里"。
- **(b) 改代码**：把 `h.cpu` 的判空改成 `assert`（与那批清理同口径），或把比较改写成不出现 `::kLiftHalt` 的形式。

判据：`node --test tools/test/lift-abi-shape.test.mjs` 全绿，且**变异**（把一处 `if (cpu_ptr == nullptr) return;`
加回、或把 `exitSites` 删一个）仍能红 —— 证明"修的是形式，不是把守卫关掉"。

## 未做

- 没修（本轮只登记；工具链档 `pnpm verify` 因此是红的）。
- 产生第 3 处 `::kLiftHalt` 与 `h.cpu` 判空的是哪条提交：未 `git log -S` 定位（`ebe3bced^` 已经红）。

## 已修（2026-12-14 · `52891013` / `556409eb`）

- `lift-abi-shape.test.mjs`：`::kLiftHalt` 计数改成**非比较出口计数**（显式排除 `==` / `!=`；保留 `exitSites == 2`）——比较不计，注释写明原因。
- `lift_abi.cpp`：`lift_proto_sync_{not_dabi,lost}` 与另 6 个函数（`lift_proto_stop` / `lift_entry_miss` / `protoStepOnce` /
  `lift_proto_shim_shell` / `guestSyncSentinel` / `callGuestSync`）的纯指针判空 → 前置 `assert`（按 `lift_abi.h` 的契约；
  保留 `cpu.calls == nullptr`——opt-in 夹具状态）。`tests/sync_call.cpp` 的调用传 `lift_proto_host(&m.cpu)`，恒非空。
- 读数：`node --test tools/test/lift-abi-shape.test.mjs` **3/3**；`cmake-test-entry.test.mjs` **3/3**；具名 CTest 6/6。
- 变异实测红：`if (cpu_ptr == nullptr) return;` 加回 ⇒ 红；`assert(h.cpu != nullptr)` 改回 `if` ⇒ 红；
  加第三个 `return cpu.running ? 0u : ::kLiftHalt;` ⇒ 红（总引用 4、比较 1、出口 3）。
- `cmake-test-entry` 侧：`NAME_DIVERGENCES` 给 5 条具名 add_test 加 `expectCase` + `why`、删 3 条过期 conformance 例外（`52891013` 同提交）。
