# 插件 hook Phase 2b：删 tick.patch 通用机制 + O(1) BIN/opcode 门

- id: REQ-01M9EBPVAG7P4F0CYE9ANNH5GY
- type: req
- status: open
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- tags: [plugin, perf, hook]

## 背景

`REQ-01M9DWBT2FWCK0917TF2TX0Y83` 的 Phase 1（`at` 形态收窄 / alchemy / field-point）与 Phase 2a
（启动索引 + 注册期 id）已落。本单只收 Phase 2b：**删 `tick.patch` 的通用 one-shot 覆盖机制** +
**O(1) BIN/opcode 门**（设计 = `repo:docs/03-emulator/plugin-hook-gate-design.md` §3/§4/§13）。

## 收什么

- **删 `tick.patch` / `InstrPatchKind` / `instrHookSetPatch` / `instrHookSetTickPatch` /
  `instrHookCancelPendingAt` / `recordPending` / `restorePending` / `targetAddressIn`**；
  `Entry` 的 13 个 patch 字段与 `instrHookProbe` 的循环 patch 段 / on_hits 后 one-shot 段一起删。
- **scriptlet 只留窄 redirect**：单槽 `ScriptletRedirect{armed,addr,raw,written}`，on_hits 后应用、
  probe 开头恢复、`scriptletReleaseAll()` 恢复；不保留通用 8 槽 / 同址合并 / 每 entry 账。
- **O(1) 门**：`id → slot`（两级 zone 表）+ 每槽点集（n_bin<10）+ 1024-bit opcode 掩码 +
  `once/waitAny` 的**临时窄 range 表**；`at` 不产生区间（Phase 1 已拒）；删 `kMaxIntervals` /
  `pos_always` / 区间合并。`rebuildGate` 可在登记点整表重建（已裁决：编辑点可多做，重点未命中路径）。
- **音频线程不参与**：`lift_instr_hook` 在 `cpu.audio_feeder` 早退；L0 单线程，不做 COW/seqlock。
- 同步：`tests/plugin_runtime.cpp` 的 4 条 `plugin/tick-patch-*`、`tests/plugin_fixtures` 的 patch 正例、
  `tests/plugin_field_switch.cpp`（Phase 1 已改新写点）、`tools/mutate-check.mjs` 的 6 条 patch 条目、
  `plugin.d.ts` 的 `Tick.patch` / `InstrHookTarget`；`docs/03-emulator/plugin-runtime.md` 的 patch 段。

## 判据

- `ctest -R '^(instr-hook|plugin-runtime|plugin-field-switch)$'` 绿；`pnpm exec tsc` 两条 plugins 链绿。
- `node tools/mutate-check.mjs --list` 绿（删掉 patch 条目后 191→185 左右，以实际为准）。
- ALCHEMY：`scenario-save17-alchemy-modes` / `alchemy` exit 0（scriptlet 仍工作）。
- SAVE23 G0/G1/G2：G1 ≈ G2（同机交替 ≥3 跑）；未命中路径每指令 guest 读 ≤3（BIN 门）、命中才读 opcode/pos。
- ⛔ 不新增单测（AGENTS §16/§18）；用现有 `plugin-runtime` / 产品 route 回归。

## 不做

- 不恢复通用 patch 的替代写法；需要“本拍临时改一个值”的场景改用 `edit.local.set` + 下一拍/下一触发点覆盖
  （`field-point-visible` 已示范）。
- 不改 guest 语义；不为某个 EA 开特判。
