# spike · S7：004AC750 的 ret esp≠0 归因（模型错 vs 真不平衡）

- id: REQ-01M8QPTWQQGKQ9RR3C3A5N1N6Z
- type: spike
- status: open
- parent: REQ-01M7JHSEZVMYB4XHEN32V7V6HJ
- tags: [aot, lift, s7, performance]

## 一句话

REIGN ④⑤ 的派发税再往下，只剩让 `00412290` / `004122E0` 进 `structured`。运行期 ESP 守卫（X）已实测证明**不够**：链尾是两类 —— `__SEH_prolog` 的可变长栈、`004AC750` 的"ret 处 esp 已知但 ≠ 0"。本单只回答后者：**是 `retn imm16` 模型错了，还是那个函数真的不平衡**。

## 已知（2026-12-01）

- 字面 E2（把 `lift_dyn` 的 `return fn(...)` 改成普通调用）**不成立**：调用点本来就是普通
  `call @lift_dyn`（`repo:apps/emulator-lift/src/aot/lift_gen_emit.cpp`），`%r` 紧接着被 `icmp`
  使用；消失的是 `lift_dyn` 自己的帧。改它 S7 判定一字不变、派发收益 0，还把最坏宿主栈从
  80 B/层抬到 128–160 B/层（`/STACK:33554432`）。
- X（运行期 ESP 守卫：`%r == resume` **且** `%st.esp == 调用前 esp + C`）实现并实测后回滚
  （实现 `19bb8f4` / 回滚 `dca7cc3`，对照用 `git show 19bb8f4`）：可结构化 6,411 → 7,610、
  首因"间接 call" 703 → 0、真守卫 126 / 宿主 call 4,798；但 60 帧定长 **dispatch 只降 0.081%**
  （11,168,079 → 11,159,041），五项语义指纹逐位相同 ⇒ 机制对、目标没解锁。
- 两条链（日志里的 `site` 是 `ret` 的 EA）：
  - `00412290 ← 004E8C21 ← 004F5AE2 ← 004EE375 ← 004EE341 ← 004EE1EB ← 004F1230`：
    可变长栈 @ `004F1248`（`__SEH_prolog`）。
  - `004122E0 ← 00409400 ← 0045BE20 ← 0045B2B0 ← 004AC750`：动态返回，ret esp 已知但 ≠ 0
    @ `004AC7B4`（`sub_4AC750` 的 `retn 10h`）。
- 热 EA 归属：`0x412290`（prologue，3 块）在 `00412290`；`0x4122E0`（body，140 入口 / 361 块 /
  1,124 insn）、`0x41237D`、`0x41284A` 都在 `004122E0`。
- **周期职责的否证**：结构化后要回 trampoline 只能发 `ret i32 <回边目标>`；实测 **1,037 条 CFG
  后边里 1,008 条目标不是可派发入口**，`0x4123F0`（循环头）也不在派发表里（8 份 `.ll` 与
  `lift_table.inc` 都查不到）⇒ 只剩 29 条能发。要覆盖 COUNTLINK 循环，先得让循环头可派发
  （闭包 / 派发表层面，另开单）。

## 要做（产出 = 结论）

1. 对 `004AC750` 链上每个静态 callee 逐条对账：调用点 EA → 目标函数 → 它所有 `ret` 站点的
   `retn imm16`，与 `ret_cleanup` 的建模（`repo:apps/emulator-lift/src/aot/lift_struct.cpp`，
   D54 方法学）比对，列出**第一个**对不上的边。
2. 判定：
   - **模型错** ⇒ 修 `ret_cleanup`（会改 esp 数据流 ⇒ 影响全部 structured 判定；必须 IR 差分 +
     五项指纹），再跑 S7 census 看 `004122E0` 是否解锁。
   - **真不平衡** ⇒ 写出 `sub_4AC750` 的逐条栈账（入口 esp → 每个 call 的清理 → `retn` 处偏移），
     裁决"已知非 0"是否值得用运行期守卫放宽（同 X 的形状，但放宽到已知值）。
3. 若 `004122E0` 解锁：跑 REIGN ④⑤ 同档 A/B（≥3 对交错，
   `repo:apps/emulator-lift/scripts/reign-move-profile.mjs`），预期 −50~70 ms（派发 10.35 M → 3.95 M）。
4. 若仍不可结构化：本单 `done`，结论写"X 方向到此为止"，下一刀转块合并 / 派发密度。

## 判据

- 每个 `retn imm16` 都带 EA；"模型错"要点名 callee + 实际清理字节；"真不平衡"要有逐条栈账。
- ⛔ 不按 EA 开特判；⛔ 不恢复字面 E2；⛔ 不动 `__SEH_prolog` 那条链（可变长栈，另开单）。

## 复现

- S7 census：`out/emulator-lift-gen.exe --exe corpus\assets\age\AGE.EXE__dumped.sectfix.EXE --roots apps\emulator-lift\aot\closure.txt --closure-gate --split 8 --out-dir <临时目录> --verbose`
  （看 `[S7 criteria]` / `[S7 downgrade]`；⛔ 别覆盖 `out/aot/`）。
- 运行期定长：`out\emulator-lift-aot.exe --present headless --skip-logo --audio off --max-frames 60 --time-limit 180 --log-level info --game-dir <安装树> --appdata <空目录>`。
