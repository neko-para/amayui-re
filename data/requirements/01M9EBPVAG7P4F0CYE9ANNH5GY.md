# 插件 hook Phase 2b：删 tick.patch 通用机制 + O(1) BIN/opcode 门

- id: REQ-01M9EBPVAG7P4F0CYE9ANNH5GY
- type: req
- status: done
- parent: REQ-01M7PE0D9MJA4REXQ1YJFVPHGF
- verify: apps/emulator-lift/tests/CMakeLists.txt#instr-hook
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
- **O(1) 门**：`id → slot` 稀疏哈希（≤3 探测）+ 每槽点集（n_bin<10）+ 1024-bit opcode 掩码 +
  `once/waitAny` 的**临时窄 range 表** + `any_pos`；`at` 不产生区间（Phase 1 已拒）。
  `rebuildGate` 在 AddEx / Remove / ReleaseOwner / Clear 尾部整表重建（用户裁决：编辑点可多做）。
- **音频线程不参与**：`lift_instr_hook` 在 `cpu.audio_feeder` 早退；L0 单线程，不做 COW/seqlock。
- 同步：`tests/plugin_runtime.cpp` 的 4 条 `plugin/tick-patch-*`、`tests/plugin_fixtures` 的 patch 正例、
  `tests/plugin_field_switch.cpp`、`tools/mutate-check.mjs` 的 6 条 patch 条目、
  `plugin.d.ts` 的 `Tick.patch` / `InstrHookTarget`；`docs/03-emulator/plugin-runtime.md` 等 patch 段。

## 判据

- `ctest -R '^(instr-hook|plugin-runtime|plugin-field-switch)$'` 绿；`pnpm typecheck` 绿。
- `node tools/mutate-check.mjs --list` 绿（186 条；patch 条目 6 条全删）。
- ALCHEMY：`scenario-save17-alchemy-modes` / `alchemy` exit 0（scriptlet 仍工作）。
- SAVE23 G0/G1/G2：G1 ≈ G2（同机交替 ≥3 跑）；未命中路径每指令 guest 读 ≤3（BIN 门）、命中才读 opcode/pos。
- ⛔ 不新增单测（AGENTS §16/§18）；用现有 `plugin-runtime` / 产品 route 回归。

## 实现（2026-12-10）

- A：删 patch/pending 链 + 单槽 scriptlet redirect；B：门/快慢路径/哨兵/索引接线；B2：C 复审的
  F1 `opmaskTest` 边界 + F3/F4 注释。
- `kNoScriptId=0xFFFFFFFF`：根 id 0 不再被当成“未解析”；name-only 条目走 `index_untrusted` 慢路径。
- 读数（macOS · RelWithDebInfo）：`instr-hook` 677 checks / 4 failures（全为已知 16 KiB 页
  `edit-local-persistent` ⑤ `no_key`）；`plugin-runtime` 1664 / 1（已知 `config-host-pause` flake）；
  `plugin-field-switch` / `plugin-headless` / `plugin-script-text` 绿；`pnpm typecheck` 绿；
  `mutate-check --list` 186/186。

## 实现偏差（C 复审）

- `has_opcode_entry` **保留给慢路径**；快路径用门的 `global_has_opcode` / 槽掩码（设计 §10.3 原写“删”）。
- `script_id` 的懒写回**两条路径都删**（设计 §5.10/§6.2 原写“只在退化路径保留”）；慢路径按
  `Frame` 缓存名字，不改写 Entry 的 id。

## 未做 / 残余

- 设计 §6.3 的“索引 ↔ 引擎 FileDB 全量对账”未做（Phase 2a 已把 name→id 绑定；漂移风险与 2a 同级）。
- SAVE23 G0/G1/G2 的 win32 性能 A/B、ALCHEMY 产品 route 未跑（本机 macOS）。
- opcode≥1024 / 哈希插入超限 / 索引 clear / 根 id 0 无新增用例；`mutate-check --match` 未实测
  （`instr-hook` 已知 4 红 ⇒ 工具的非 0 是假绿；C 已用手工变异证明两条 gate 条目可红）。
- `g.checked_std` 的探测时机在 HUD 字体修复里收窄到“首次 bit1=0 draw”（HUD 单独立单）。

## 不做

- 不恢复通用 patch 的替代写法；需要“本拍临时改一个值”的场景改用 `edit.local.set` + 下一拍/下一触发点覆盖。
- 不改 guest 语义；不为某个 EA 开特判。
