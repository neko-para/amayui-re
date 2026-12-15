# C1a — diagnostic-only entry-origin / external-target audit (v13 Route C)

> 入库说明（2026-12-16）：本文件是 `.tmp/v13-c1a/report.md` 的入库副本；实现提交 `415773cf`；原始日志与提取脚本在 `logs/c1a/`（`audit-1332.log`、`audit-all.log`、`analysis-tables.md`、`analyze-c1a.mjs`、`baseline-out-aot.json`、`golden-new.log`、`build-gen-final2.log`）。`probe-all.log` / `probe-sanity-1332.log` 与 T0 已入库日志字节相同，未重复入库；`golden_new.ll` / `unsupported.txt` 未入库。独立变更复审结论 ACCEPT，见 `c1a-change-review.md`；复审日志在 `logs/c1a-change-review/`。

- Date: 2026-12-16 (Asia/Shanghai)
- Baseline: main `E:\Projects\amayui-re` and dev `E:\Projects\amayui-re-dev`, both clean at HEAD `d4b71549` before this task.
- Code tree for this audit: `E:\Projects\amayui-re-dev` (uncommitted working-tree changes; see §1).
- Artifact tree: `E:\Projects\amayui-re\.tmp\v13-c1a\` (only this directory was written for logs/report; `main` git status is clean).
- Scope: **diagnostic-only implementation**. No product selection, emit default, `aot/closure.txt`, requirements, docs, AGENTS, CTX, corpus, saves, or `out/aot` product artifacts were modified. No commit/merge/reset/rebase. No full test suites / full CTest / pnpm.
- Diagnostic name: **`--c1a-audit`** (implies `--proto-dabi-probe`; probe-only; writes no `.ll` / pin / table / dispatch / unsupported artifact).

## 0. TL;DR

- Entry-origin histogram (all 8,331 components / 34,161 entries) is reproduced with overlap-aware flags. Every entry has at least one derived origin flag (`other=0`).
- The old `candidates-uref=225` is confirmed to be a **site count** under the current 1,003-root D selection: it splits into **110 sites / 13 distinct non-root entries** + **115 sites / 50 distinct unselected roots** (not 225 non-root targets). Under all-component D selection it is a different set entirely.
- Under the target single-entry D model (D roots + 4 U exception components + no non-root D dispatch), the initial measurable need is **N₀ = 76 distinct non-root entries** (59 static cross-component jmp/jcc/fallthrough, 1 call-return, 16 jump-table items).
- Simulating promotion (partition root seeds, fixed blocks/S1) reaches a fixed point at **N_fixed = 83 promoted EAs**, **7 simulation rounds**, **8,414 components**, **8,410 D roots**, **168 U-exception entries**, **8,578 expected table rows = 8,495 + 83**, remaining measurable N = 0. Baseline simulation without promotion reproduces the initial 8,331 / 8,327 / 168 / N=76 exactly.
- C1 dependency evidence: 25,101 local D call-return sites (BAIL/resume matching surface), 135 root-resume call-return sites (root-resume tail transfer surface), 3,018 D dynamic-call sites + 166 D dynamic-jmp sites + 328 import-thunk roots, 70 jump tables (46 all-local / 19 mixed / 5 no-local; 65 switches emitted), 328 import thunks (98 in shell list, 230 not), 4 U-exception components / 168 entries.
- Default behavior: generator build exit 0; default golden output SHA-256 unchanged (`C883C69F...FBE23`); `out/aot` file hashes unchanged (0 changed / 0 extra); T0 all-component and sanity probe logs byte-identical to T0's committed logs; sanity control still `1003/329`.
- No CTest/mutation entry added (rationale in §9).

---

## 1. Files changed / git status

Dev (`E:\Projects\amayui-re-dev`), working tree (uncommitted):

```text
 M apps/emulator-lift/src/gen/lift_gen.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.cpp
 M apps/emulator-lift/src/gen/lift_gen_emit.h
```

What each change is (all diagnostic-only; default paths unchanged):

- `lift_gen.cpp`
  - new CLI flag `--c1a-audit` (also in `--help`); sets `Options::c1a_audit` and forces probe-only mode;
  - `BuildRun` now snapshots the final Explorer's five soft-root sets and `explorer_entries` (diagnostic inputs for origin/partition simulation);
  - `JumpTableFoldStats` records the entries brought in by each folded item component (origin overlap);
  - Explorer exposes its five soft-root sets;
  - new audit code (entry-origin histogram, external-target inventory, N/promotion partition simulation, C1 dependency counts) and its report call after the T0 probe report.
- `lift_gen_emit.h` / `lift_gen_emit.cpp`
  - `GenEmitStats::proto_dabi_probe_survivors` saved at the probe return point in probe-only mode (the effective D-eligible survivor set), so the audit can recompute selection-dependent tail candidates. Default mode never fills it and does not execute the probe return.
  - No classification, emission, pin, table, or default-path behavior changed.

Main (`E:\Projects\amayui-re`) git status: clean (the report/logs are in ignored `.tmp/v13-c1a`, which is allowed by the task).

No docs/requirements/AGENTS/CTX/corpus/saves were edited. No `aot/closure.txt` edit. No `out/aot` product-artifact edit (verified by hash manifest; §8).

---

## 2. Exact commands / exit codes

All builds used `--parallel 4` and `CMAKE_BUILD_PARALLEL_LEVEL=4`.

### 2.1 Generator build

```powershell
cd E:\Projects\amayui-re-dev\apps\emulator-lift
$env:CMAKE_BUILD_PARALLEL_LEVEL='4'
cmake --build out --target emulator-lift-gen --parallel 4
```

- Exit code: **0** (17 ninja steps; logs `build-gen*.log`).

### 2.2 T0 all-component probe (consistency check)

```powershell
cd E:\Projects\amayui-re-dev
.\apps\emulator-lift\out\emulator-lift-gen.exe `
  --exe .\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --roots .\apps\emulator-lift\aot\closure.txt `
  --closure-gate `
  --proto-dabi-probe `
  --ir-target-cpu x86-64 `
  --ir-target-features +cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87 `
  --intrinsics .\apps\emulator-lift\aot\intrinsics.txt `
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail `
  --host-call-nonstruct --devirt-jmptab --quiet
```

- Exit code: **0**. Output log: `probe-all.log`.
- SHA-256 equals T0's `all-components.log` (`41D50552...F8AE6`); byte-identical.

### 2.3 T0 sanity control (1,332 closure roots)

Same as §2.2 plus `--proto-dabi-file .\apps\emulator-lift\aot\closure.txt`.

- Exit code: **0**. Output log: `probe-sanity-1332.log`.
- SHA-256 equals T0's `sanity-1332.log` (`F639C9AB...F6332D`); byte-identical.
- Key readings: `specialized=1003 skipped=329 of 1332`, `eligible=1003`, `dispatch-entries=34161`.

### 2.4 C1a audit — all-component D selection

Same as §2.2 but with `--c1a-audit` and **without** `--proto-dabi-file`:

```powershell
.\apps\emulator-lift\out\emulator-lift-gen.exe `
  --exe .\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --roots .\apps\emulator-lift\aot\closure.txt `
  --closure-gate `
  --c1a-audit `
  --ir-target-cpu x86-64 `
  --ir-target-features +cmov,+cx8,+fxsr,+mmx,+sse,+sse2,+x87 `
  --intrinsics .\apps\emulator-lift\aot\intrinsics.txt `
  --tick-inline --gpr-ssa --gpr-ssa-join --resume-tail --edge-tail `
  --host-call-nonstruct --devirt-jmptab --quiet
```

- Exit code: **0**. Output log: `audit-all.log`.
- Selection: requested=8,331 (all component roots), probe survivors=6,839, target-D requested=8,327, target-D survivors=6,837.

### 2.5 C1a audit — control selection (1,332 requested)

Same as §2.4 plus `--proto-dabi-file .\apps\emulator-lift\aot\closure.txt`.

- Exit code: **0**. Output log: `audit-1332.log`.
- Selection: requested=1,332, probe survivors=1,003, target-D requested=1,330.
- Reproduces the control tail count: `uref-sites=225`.

### 2.6 Golden / default-output check

```powershell
.\apps\emulator-lift\out\emulator-lift-gen.exe `
  --exe .\corpus\assets\age\AGE.EXE__dumped.sectfix.EXE `
  --roots .\apps\emulator-lift\tests\ir\roots_golden.txt `
  --out E:\Projects\amayui-re\.tmp\v13-c1a\golden_new.ll `
  --no-close-calls --no-close-stores --no-close-data --no-close-jmptab --no-s7
```

- Exit code: **0**. Output: `golden_new.ll` (57,368 B), SHA-256 `C883C69FBD7E297EDDFB712CB6B26E677D40D2E7C15A077BB69907130ECFBE23` = existing dev `out/aot/golden_gen.ll` hash.

### 2.7 Table extraction (analysis only)

```powershell
node E:\Projects\amayui-re\.tmp\v13-c1a\analyze-c1a.mjs > E:\Projects\amayui-re\.tmp\v13-c1a\analysis-tables.md
```

- Exit code: **0**. `analyze-c1a.mjs` contains the known callback EA list (copied from T0/design analysis, not product code) and only parses the audit logs.

---

## 3. Definitions / derivations

### 3.1 Entry

An **entry** is one EA in `GenComponent::entries`. The union over components = `dispatch_entries` = pin `ENTRIES` = 34,161. Current accounting: component-entries-sum = 34,161, unique EAs = 34,161 (entries are unique across components); non-root entries = 25,830; D non-root entries = 25,666; 4 U-exception components = 168 entries (164 non-root + 4 roots).

### 3.2 Entry origin flags (overlap-aware; derived from generator data only)

- `component-root`: `ea == comp.root`.
- `call-return`: some component block ends in `Call` and its resume EA (`ea + length`) equals this entry.
- `static-jcc-fallthrough`: some component block's `jcc` target or fallthrough (including non-terminated fallthrough) equals this entry.
- `static-jmp`: some component block's static `jmp rel32` target equals this entry.
- `jump-table-d21`: entry is in `run.part.jump_table.added` (D21 `addJumpTableEntries`).
- `folded-jump-table-item`: entry was brought in by a `JumpTableItem` component merged by `foldJumpTableCaseRoots` (includes the item root and its entries).
- Flags can overlap (e.g. an EA can be a call-return and a jcc target and an old root). Primary/origin precedence is reported separately (root > call-return > jcc > jmp > d21 > folded).

Root-origin subcategories use the final live Explorer soft-root sets, closure roots, and `run.part.promoted`:

- `closure-root`, `soft-call`, `soft-store`, `soft-data`, `soft-jmptab`, `soft-jmptab-item`, `promoted`, `other-root`.

Role flags (cross-cut, not origin):

- `closure-component-internal` / `soft-root-component-internal` / `promoted-component-internal`: non-root entry inside a component whose root came from that origin;
- `u-exception-component-entry`: any entry of the 4 U components;
- `host-hook-entry`, `plugin-init-entry`, `known-seh-entry`: EA in the generator's explicit policy sets (`structure.host_hook_eas`, `structure.plugin_init_eas`, known SEH EAs `0x41389A`, `0x513B90`, `0x4BB51C`).

**Not statically determinable** from generator data (explicitly not invented):

- runtime target values of `call reg/mem`, `jmp reg/mem`, `ret` (reg/stack/table values);
- runtime SEH handler/Transfer EAs coming from an exception chain;
- runtime shim-stub EAs allocated by the shim registry;
- runtime callback EAs outside the known static callback list;
- runtime reachability of statically present edges (origin says how an entry was created, not whether it executes).

### 3.3 External target classification

For a static edge from source component S to target T, T is classified by current component/entry ownership:

- `Local`: T is a block of S itself (internal edge; not an external target).
- `DRoot`: T is the root of a non-U component.
- `UExceptionEntry`: T is any entry of one of the 4 U-exception components (root or non-root).
- `DNonRootEntry`: T is an entry of a non-U component but is not that component's root.
- `ShimStub`: T is in the shim stub page range (`structure.shim_begin..shim_end`).
- `Dropped`: T is a dropped leader/block.
- `OtherCompBlock`: T is a block owned by another component but is not an entry.
- `Unknown`: T is none of the above.

Edge types: static `call` target, `call-return` (resume), static `jmp`, `jcc`, `jcc-fall`, `fallthrough`; dynamic call kinds `dynamic-call`, `import-reg-shell/nonshell`, `import-slot-shell/nonshell`; dynamic jmp kinds `dynamic-jmp`, `import-thunk`.

### 3.4 N and the fixed-point simulation

**N** = distinct EAs that are non-root entries of non-U components and, under the target single-entry D model (D component roots + 4 U exceptions + no non-root D dispatch), still need an external entry. Derived reasons:

- `static-tail`: static cross-component `jmp` / `jcc` / `jcc-fall` / `fallthrough` target is a D non-root entry;
- `static-call`: static call target is a D non-root entry (none currently);
- `call-return`: call resume is a D non-root entry outside its component (1 currently);
- `jump-table`: a jump-table item is a D non-root entry and is not covered by an emitted devirt switch;
- `known-external`: explicit host/SEH/hook/plugin EA that is a D non-root entry (none currently).

Separately reported (not counted in N; zero currently): `nonentry-block` (static target is another component's non-entry block), `jmptable-nonentry`, `unknown-target`.

**Promotion simulation**: re-run only partition + D21 + fold using the initial run's fixed blocks, S1 jump-table recognition, soft roots, and Explorer entry set. Promoted EAs are added as partition root seeds and are treated as durable roots (excluded from `item_roots` so fold cannot merge them back). No decoding / S1 re-run, no selection file change, no artifact write. Baseline (no promotion seed) must reproduce the initial component shape; it does exactly (8,331 / 8,327 / 168 / N=76 / folded=578).

---

## 4. Entry-origin histogram

All 8,331 components / 34,161 entries (selection-independent):

| origin flag | entries | distinct EAs |
|---|---:|---:|
| component-root | 8,331 | 8,331 |
| call-return | 25,401 | 25,401 |
| static-jcc-fallthrough | 2,452 | 2,452 |
| static-jmp | 958 | 958 |
| jump-table-d21 | 6 | 6 |
| folded-jump-table-item | 1,287 | 1,287 |

Overlap distribution (number of origin flags per entry): `1 flag=30,340 · 2=3,379 · 3=431 · 4=11`; **no 0-flag entries**.

Primary origin (precedence root > call-return > jcc > jmp > d21 > folded):

| primary origin | entries |
|---|---:|
| component-root | 8,331 |
| call-return | 25,254 |
| static-jcc-fallthrough | 101 |
| static-jmp | 1 |
| jump-table-d21 | 0 |
| folded-jump-table-item | 474 |
| other | 0 |

Root origin (live component roots; sum 8,331):

| root origin | components |
|---|---:|
| closure-root | 1,332 |
| promoted | 473 |
| soft-call | 2,579 |
| soft-data | 2,832 |
| soft-jmptab | 663 |
| soft-store | 452 |
| soft-jmptab-item | 0 (all folded) |

Role flags: closure-component-internal=6,537; soft-root-component-internal=17,726; promoted-component-internal=1,567; u-exception-component-entry=168; host-hook-entry=2; plugin-init-entry=1; known-seh-entry=3.

Notes:

- The current 8,331-component shape already contains **473 promoted roots** (a generator-internal promotion, not closure.txt). This answers the design-review open question about the exact count.
- `soft-jmptab-item` component roots are all folded into their owners in this shape; 578 item-root components were merged (see §5.3), and their entries are part of the 1,287 `folded-jump-table-item` flag count.
- The histogram is for the current soft-root/component model; it is not a function-only/S4 histogram.

---

## 5. External target inventory (all-component audit)

Full generated inventory keys are in Appendix A; key tables below.

### 5.1 Static control-flow edges (sites / distinct target EAs)

| edge | source | target class | sites | distinct |
|---|---|---|---:|---:|
| call | D | DRoot | 19,966 | 3,544 |
| call | D | UExceptionEntry | 1 | 1 |
| call | D | Local | 13 | 11 |
| call | U | DRoot | 112 | 54 |
| call | U | UExceptionEntry | 1 | 1 |
| call-return | D | DRoot | 135 | 135 |
| call-return | D | DNonRootEntry | 1 | 1 |
| call-return | D | Dropped | 6 | 6 |
| call-return | D | Local | 25,101 | 25,101 |
| call-return | U | Local | 164 | 164 |
| jmp | D | DRoot | 2,609 | 623 |
| jmp | D | UExceptionEntry | 2 | 2 |
| jmp | D | DNonRootEntry | 146 | 21 |
| jmp | D | Local | 4,896 | 3,970 |
| jmp | U | DRoot | 2 | 2 |
| jmp | U | Local | 14 | 10 |
| jcc | D | DRoot | 580 | 174 |
| jcc | D | UExceptionEntry | 2 | 2 |
| jcc | D | DNonRootEntry | 122 | 40 |
| jcc | D | Local | 22,946 | 19,146 |
| jcc | U | Local | 77 | 58 |
| jcc-fall | D | DRoot | 71 | 71 |
| jcc-fall | D | DNonRootEntry | 1 | 1 |
| jcc-fall | D | Local | 23,574 | 23,574 |
| jcc-fall | U | Local | 77 | 77 |
| fallthrough | D | DRoot | 286 | 286 |
| fallthrough | D | DNonRootEntry | 7 | 7 |
| fallthrough | D | Local | 9,793 | 9,793 |
| fallthrough | U | Local | 27 | 27 |

There are **0** static edges to `ShimStub`, `OtherCompBlock`, or `Unknown` in this audit. Static call targets are all roots / U entries / local own-component blocks; there are **0** static call targets to D non-root entries.

### 5.2 Dynamic / computed targets

| call operand kind | source D | source U |
|---|---:|---:|
| `dynamic-call` (not statically resolved) | 3,018 | 27 |
| `import-reg-shell` | 111 | 6 |
| `import-reg-nonshell` | 367 | 2 |
| `import-slot-shell` | 354 | 5 |
| `import-slot-nonshell` | 1,413 | 11 |

- Indirect `jmp`: **166** D dynamic-jmp sites + **328** D import-thunk roots (each has its `jmp [IAT slot]` site).
- Import thunks: **328** root components total; **98** have their slot in the 48-slot shim shell list, **230** do not.
- Static calls into import thunks: D **452 sites / 313 distinct**; U **14 / 14**.
- The non-shell import call sites (1,413 + 367 in D; 11 + 2 in U) are the S5 coverage surface, not dynamic targets. The 3,018 D dynamic-call and 166 D dynamic-jmp sites are the runtime-unknown target surface for C1b's lookup ladder (including potential shim stub targets at runtime).

### 5.3 Jump tables / D21 / fold

From `run.jmptab.tables` and `run.devirt`:

| metric | count |
|---|---:|
| recognized tables | 70 |
| all-local tables | 46 |
| mixed tables | 19 |
| no-local tables | 5 |
| devirt switch emitted | 65 |
| switch not emitted | 5 |
| table items (rows) | 714 |
| nonlocal items | 75 |
| distinct nonlocal item EAs | 74 |
| item class: Local | 639 sites / 578 distinct |
| item class: DRoot | 58 / 58 |
| item class: DNonRootEntry | 17 / 16 |
| D21 added entries | 6 |
| folded item components | 578 |

- All 16 distinct D non-root jump-table item EAs are in one owner (`0x448050`); they are not covered by an emitted switch and appear as `N jump-table` (17 hits / 16 distinct).
- The 5 tables without an emitted switch are the 5 no-local tables; mixed tables emit an in-function switch for their local cases but their default path goes through the dynamic HANDOFF.
- No jump-table item is a U-exception entry or shim/dropped/unknown in this audit.

### 5.4 Tail candidates — correcting `candidates-uref=225`

Definition: selected source D components; static non-local `jmp`/`jcc`/fallthrough sites classified with the current `protoTailKindOf` rules (hook/shim/dropped/intrinsic/import-thunk excluded; target in D selection = DRoot; else target in dispatch entries with owner = URef). URef targets are then classified by ownership.

| selection | selected roots | droot sites / distinct | uref sites / distinct | URef classes |
|---|---:|---:|---:|---|
| all-component requested (8,331) | 8,331 | 3,549 / 818 | 279 / 61 | NonRootEntry 276/59; UExceptionEntry 3/2 |
| target-D requested (8,327) | 8,327 | 3,546 / 817 | 280 / 62 | NonRootEntry 276/59; UExceptionEntry 4/3 |
| all-component survivors (6,839) | 6,839 | 2,634 / 556 | 428 / 158 | NonRootEntry 157/40; Root 270/117; UExceptionEntry 1/1 |
| target-D survivors (6,837) | 6,837 | 2,632 / 555 | 429 / 159 | NonRootEntry 157/40; Root 270/117; UExceptionEntry 2/2 |
| control requested (1,332) | 1,332 | 40 / 31 | 311 / 91 | NonRootEntry 118/16; Root 193/75 |
| control survivors (1,003) | 1,003 | 16 / 13 | 225 / 63 | NonRootEntry 110/13; Root 115/50 |

Conclusions:

- **The old 225 is a site count**, and only **13 distinct non-root entry targets** (110 sites) lie behind it; the other 50 distinct URef targets (115 sites) are unselected roots. Therefore it is not and never was a non-root target count (design review M3 is confirmed).
- Under all-component D selection the structural non-root target count is **59 distinct EAs** (276 static-tail sites) — the same number as the `NonRootEntry` URef class under the all-component requested selection. The exact all-component site count depends on the definition of "selection" (requested vs probe survivors); both are reported above.

### 5.5 Known callback EAs (49 remaining + 2 already-D)

All 51 known static callback EAs are **component roots** (0 non-roots), none is a U exception. Root origins: 2 closure roots (`0x45EAC0`, `0x4B92F0`), 3 soft-jmptab roots (`0x43BEA0`, `0x4D5E40`, `0x4F80E0`), the remaining 46 soft-data roots. T0 eligibility under all-component probe: **35 eligible / 16 skipped** (2 already-D eligible + 33 remaining eligible; 16 remaining S5 skips). Their entry counts range 1–146; full per-EA table in Appendix A.

Because they are component roots, under the target single-entry D model they remain roots and require **no promotion**; N from callbacks is 0. The 16 skipped callbacks remain coverage work (all S5 call-site), exactly as T0 reported.

### 5.6 Known exception / host entries

All explicit known host entries are in the 4 U-exception components:

- U roots: `0x41389A` (U-seh, 5 entries), `0x513B90` (U-seh, 3), `0x4BA6B0` (U-hook, 17), `0x4BA890` (U-hook, 143).
- Host hook EAs `0x4BA718`/`0x4BAA33` are U-exception entries (not roots); plugin init `0x4BB412` is a U-exception entry; known SEH continuation `0x4BB51C` is a U-exception entry.
- No known host/SEH/hook/plugin EA is a D non-root entry. Runtime SEH handler/Transfer EAs remain not statically enumerable.

---

## 6. N / promotion fixed-point simulation

### 6.1 N initial (all-component target model)

| reason | distinct EAs | reason hits (sites/items) |
|---|---:|---:|
| static-tail | 59 | 276 |
| static-call | 0 | 0 |
| call-return | 1 | 1 |
| jump-table | 16 | 17 |
| known-external | 0 | 0 |
| **N (union)** | **76** | |
| extra: nonentry-block / jmptab-nonentry / unknown-target | 0 | 0 |

Composition notes:

- static-tail 276 hits = jmp 146 + jcc 122 + jcc-fall 1 + fallthrough 7; union is 59 distinct EAs.
- The single call-return N entry is `0x4346EC` (owner `0x4344A0`).
- The 16 jump-table N entries are the 16 D non-root items in owner `0x448050` (not covered by an emitted switch).
- Full 76-EA list is in Appendix A / `analysis-tables.md`.
- These numbers are independent of the requested `--proto-dabi-file` selection (N is defined over all components); the control run therefore reports the same N/fixed point while its tail candidates reflect the subset selection.

### 6.2 Fixed point

Baseline simulation with no promotion: components=8,331, D-roots=8,327, U-entries=168, N=76, folded=578 (exact initial reproduction).

| simulation round | promoted cumulative | components | D roots | U entries | N after round | folded components |
|---|---:|---:|---:|---:|---:|---:|
| 1 | 76 | 8,407 | 8,403 | 168 | 2 | 549 |
| 2 | 78 | 8,409 | 8,405 | 168 | 1 | 547 |
| 3 | 79 | 8,410 | 8,406 | 168 | 1 | 546 |
| 4 | 80 | 8,411 | 8,407 | 168 | 1 | 545 |
| 5 | 81 | 8,412 | 8,408 | 168 | 1 | 544 |
| 6 | 82 | 8,413 | 8,409 | 168 | 1 | 543 |
| 7 | 83 | 8,414 | 8,410 | 168 | 0 | 542 |

Fixed point: **yes**, **83 promoted EAs**, 7 rounds, components **8,414**, D roots **8,410**, U entries **168**, expected table rows **8,578 = 8,495 + 83**, remaining measurable N = 0.

Final component root set = the original 8,331 component roots + the 83 promoted EAs (the closure root set remains 1,332 and `aot/closure.txt` is unchanged). Of the 83 promoted EAs, 36 were folded JumpTableItem roots that stay durable roots (so the number of folded item components drops from 578 to 542); the net component count is exactly 8,331 + 83.

Additional N EAs introduced by promotion (all static-tail, i.e. new cross-component static targets created by splitting components at promoted roots):

- round 1: `0x4E75E4` (owner `0x4E7530`), `0x4E7A47` (owner `0x4E7960`);
- rounds 2–7: `0x4E75EC`, `0x4E75F4`, `0x4E75FC`, `0x4E7604`, `0x4E7617` (all owner `0x4E7530`).

All 7 additional EAs are promoted in the next round(s); total promoted = 76 + 7 = 83. Folded components fall from 578 to 542 (36 of the promoted EAs are folded item roots that become durable roots and are no longer folded).

Implications for the pending promotion decision:

- If promotion is approved, the target entry/table row count in the current model is **8,578** and `FUNCTIONS` would become **8,414** (from 8,331); `ROOTS` (closure roots) remain 1,332 and `aot/closure.txt` is unchanged.
- If promotion is rejected, the single-entry D model does **not** close on this measurable set (N_fixed=83 > 0); the alternatives remain S4 (deferred), broadening U exceptions, or accepting loud-stop/non-closure (not a target shape).
- The simulation measures the static + known jump-table set. It does **not** include runtime-unknown dynamic call/jmp targets, runtime SEH handler EAs, or callbacks outside the known list; see §10.

---

## 7. C1 dependency evidence (static generator data)

Counts below are from the all-component audit (all current components as potential D bodies, U exceptions separated).

### 7.1 Call / resume (BAIL matching, root-resume tail transfer)

| dependency | D source | U source |
|---|---:|---:|
| static call → D root | 19,966 sites / 3,544 distinct | 112 / 54 |
| static call → U exception entry | 1 / 1 | 1 / 1 |
| static call → local block | 13 / 11 | 0 |
| static call → D non-root entry | 0 | 0 |
| call-return local (BAIL/resume matching surface) | 25,101 / 25,101 | 164 / 164 |
| call-return → D root (root-resume tail transfer surface) | 135 / 135 | 0 |
| call-return → D non-root entry | 1 / 1 | 0 |
| call-return → dropped | 6 / 6 | 0 |

- **BAIL/resume** evidence: 25,101 local D call-return sites; the current emitter only checks `status == 0` at D→D calls, so the C1b BAIL-match mechanism has a large local-resume surface.
- **root-resume tail transfer**: 135 sites / 135 distinct D root targets; current emitter emits HANDOFF (`ResumeD2d`), not an in-frame tail transfer. This validates the design's second control-flow mechanism.
- The single D non-root external call-return (`0x4346EC`, owner `0x4344A0`) is in N and would require promotion/fail.
- U→D static calls: 112 sites / 54 distinct D roots currently go through the U old-body gate; C1b's `@lift_d_` redirection has this surface.

### 7.2 Dynamic call/jmp and shim/import

- D dynamic-call sites (not statically resolved): **3,018**; D dynamic-jmp sites: **166**; U dynamic-call: **27** (no U dynamic-jmp sites recorded).
- Import thunk roots: **328** (D); 98 slot-in-shell, 230 slot-not-in-shell.
- Static calls into import thunks: D 452 / 313 distinct; U 14 / 14.
- Static IAT-shaped call sites (D): slot-shell 354, slot-nonshell 1,413, reg-shell 111, reg-nonshell 367; (U): slot-shell 5, slot-nonshell 11, reg-shell 6, reg-nonshell 2.
- This validates the design review M2 concern: the dynamic ladder must explicitly cover shim stubs / import thunks, and the non-shell import sites are not dynamic-handleable — they are S5 coverage blockers (currently the D emitter fails S5 for them).

### 7.3 Jump tables / mixed tables

- 70 tables; 46 all-local, 19 mixed, 5 no-local; 65 emitted switches, 5 not emitted; 714 item rows, 75 nonlocal items, 74 distinct nonlocal EAs; 58 distinct nonlocal D roots + 16 distinct D non-root entries.
- 6 D21-added entries; 578 folded item components.
- The 16 D non-root jump-table entries are in owner `0x448050` and are not covered by an emitted switch; they are N jump-table candidates. Mixed tables (19) emit switches only for their local cases; their default path remains a dynamic HANDOFF, so their nonlocal items are the dynamic concern.

### 7.4 SEH / hook / exception

- 4 U-exception components / 168 entries (5 + 3 + 17 + 143); U roots and known host entries listed in §5.6.
- Known host hook entries 2, plugin init 1, known SEH continuation 1 (plus 2 U-seh roots) — all U-exception entries/roots, none D non-root.
- Runtime SEH handler/Transfer EAs and runtime callback EAs outside the known 51 are not statically enumerable; this remains a residual risk, not measured by N.

---

## 8. Default-behavior verification

- Generator build: exit **0** (`build-gen-final2.log`; 17 steps, `--parallel 4`).
- Default golden output: `golden_new.ll` (generated by the new generator) SHA-256 `C883C69FBD7E297EDDFB712CB6B26E677D40D2E7C15A077BB69907130ECFBE23` = existing `out/aot/golden_gen.ll`; exit **0**.
- `out/aot` product artifacts: compared every file against `baseline-out-aot.json` (recorded before code changes): **0 changed, 0 extra**. The 30-file baseline includes `lift_aot.part00..07.ll/.obj`, `lift_pin.h`, `lift_table.inc`, `lift_aot.split.txt`, `golden_gen.ll`, `fsgs_dabi.*`, `rep_stosd.*`, `unsupported.txt`, etc.
- T0 probe consistency:
  - all-component `probe-all.log` SHA-256 = T0 `all-components.log` = `41D5055255EEC40F40B4A7A9308A1BA9F856BB5252563D8ADE40B5B86C5F8AE6`;
  - sanity `probe-sanity-1332.log` SHA-256 = T0 `sanity-1332.log` = `F639C9AB684377616A014450FBDAD86D8C82AAF8D760CEEA6A00FFD8BEF6332D`.
  - Sanity readings: `specialized=1003 skipped=329 of 1332`; entries `34161 / 25830 / 5311 / max 242 (root 0x4B0833)`.
- The audit path returns before any artifact write (same probe-only return point as T0); no `unsupported.txt` / `.ll` / pin / table was written by the audits.
- Audit accounting check: `entries-union=34161 dispatch-entries=34161 OK; N-subset-of-entries=OK`.

---

## 9. Tests not run / guard decision

**Not run** (per task, AGENTS §18, and build parallelism cap):

- no full CTest, no full `pnpm test` / `pnpm verify` / `pnpm test:mutation`;
- only the `emulator-lift-gen` target was built (parallel 4);
- no boot / SAVE / A/B / runtime trace;
- no game or saves run.

**No new CTest or mutation entry added** — reasoning (AGENTS §5.3 / §10 / §16 and the task's test discipline):

- `--c1a-audit` is a read-only measurement/diagnostic surface. It does not change guest-visible semantics, emitted IR, selection, pins, tables, or product artifacts. Deleting the audit code only makes the readings unavailable; it does not make any product behavior silently wrong.
- The three-question threshold for a guard/mutation (user-visible error or data loss; silent failure; removing it would let an error silently pass) is not met by entry-origin/target/N statistics.
- The regression surface used instead is the default-output golden hash + no-`out/aot`-diff + byte-identical T0 probe logs + sanity 1003/329. If the audit is later turned into a product selection or emit path, that would be a different unit requiring shape guards; C1a itself is not that unit.

---

## 10. Residual risks / blockers

1. **Runtime dynamic targets not enumerated.** N/fixed point cover static edges, statically known jump-table items not covered by an emitted switch, and explicit known host/SEH/hook/plugin EAs. They do not cover runtime values of `call reg/mem` (3,018 D sites), `jmp reg/mem` (166 D sites), runtime SEH chain handler/Transfer EAs, runtime shim-stub EAs, or callback EAs outside the known 51. Those remain loud-stop/lookup-ladder risks for C1b.
2. **Promotion policy is pending.** N_fixed=83 means the single-entry target shape does not close on the measurable set without promotion (or S4 / broader U exceptions / accepted non-closure). This audit does not perform promotion and does not change selection/closure.
3. **Simulation assumptions.** The fixed-point simulation keeps blocks/S1 fixed, uses the existing structure policy sets for switch detection, and treats promoted roots as durable (never re-folded). It reproduces the baseline exactly, but is a simulation, not a generated C1b artifact; actual C1b generation/coverage/IR size (22 MiB split cap) remains unmeasured (T0 also did not emit all-D).
4. **N is conservative in one dimension and incomplete in another.** Adding jump-table default targets as needs is conservative (if runtime tables never hit them, N could be lower); runtime dynamic targets are not included (N could be higher in reality). The 16 jump-table N EAs are specifically the non-local-branch candidates of owner `0x448050`.
5. **Soft-root / component model dependency.** All readings are for the current 8,331-component soft-root shape (including 473 existing promoted roots); S4/function-only or a future component change will change the histogram, N, and fixed point. Promotion itself alters the component baseline and C2 skip set, so C2 scheduling should not freeze the pre-promotion histogram.
6. **4 U exceptions remain whole components** (168 entries, 4 mixed components). C1b's U exception policy is still a requirement-text item (not changed here); the `0x4BB51C` / `0x4BA718` / `0x4BAA33` / `0x4BB412` entries are all currently inside the U-hook component, not covered by BAIL.
7. **Diagnostic scaffolding.** `--c1a-audit` is CLI-only and not wired into CMake or product selection. It should be removed (or kept documented) with the T0/C3 diagnostic scaffolding; it must not become a product selection path.
8. **HANDOFF continuation targets not inventoried.** The audit does not explicitly inventory `@lift_call_guest_sync` / `@lift_proto_step` HANDOFF continuation targets; these were not measured here, and C1b must account for them.

---

## 11. Artifacts under `.tmp/v13-c1a`

| file | purpose |
|---|---|
| `report.md` | this report |
| `build-gen*.log` | generator build logs (exit 0) |
| `probe-all.log` | T0 all-component probe rerun (byte-identical to T0) |
| `probe-sanity-1332.log` | T0 sanity probe rerun (byte-identical to T0) |
| `audit-all.log` | all-component `--c1a-audit` raw log |
| `audit-1332.log` | 1,332-root control `--c1a-audit` raw log |
| `golden_new.ll` / `golden-new.log` | default golden output + log (hash match) |
| `baseline-out-aot.json` | pre-change `out/aot` SHA-256 manifest |
| `analyze-c1a.mjs` | analysis-only table extractor (callback list here, not product) |
| `analysis-tables.md` | generated tables (appended below) |
| `unsupported.txt` | golden generation's unsupported list (empty normal state) |

---

---

# Appendix A — full generated tables (analysis-tables.md)

# C1a analysis tables

## Entry-origin histogram (all 8,331 components / 34,161 entries)

| origin flag | entries | distinct EAs |
|---|---:|---:|
| component-root | 8331 | 8331 |
| call-return | 25401 | 25401 |
| static-jcc-fallthrough | 2452 | 2452 |
| static-jmp | 958 | 958 |
| jump-table-d21 | 6 | 6 |
| folded-jump-table-item | 1287 | 1287 |

`c1a-audit: origin-basis components=8331 entries(component-entries-sum)=34161 unique-eas=34161 dispatch-entries=34161 non-root=25830`

`c1a-audit: origin-overlap-hist (flag-count -> entries): 1=30340 2=3379 3=431 4=11`

`c1a-audit: origin-primary (precedence root>call-return>jcc>jmp>d21>folded): component-root=8331 call-return=25254 static-jcc-fallthrough=101 static-jmp=1 jump-table-d21=0 folded-jump-table-item=474 other=0`

### Root origin (live component roots)

| root origin | components |
|---|---:|
| closure-root | 1332 |
| promoted | 473 |
| soft-call | 2579 |
| soft-data | 2832 |
| soft-jmptab | 663 |
| soft-store | 452 |

## External target inventory (all-component audit)


### Static control-flow edges (target.<edge>.<src>.<class>)

| key | sites | distinct EAs |
|---|---:|---:|
| target.call-return.D.DNonRootEntry | 1 | 1 |
| target.call-return.D.DRoot | 135 | 135 |
| target.call-return.D.Dropped | 6 | 6 |
| target.call-return.D.Local | 25101 | 25101 |
| target.call-return.U.Local | 164 | 164 |
| target.call.D.DRoot | 19966 | 3544 |
| target.call.D.Local | 13 | 11 |
| target.call.D.UExceptionEntry | 1 | 1 |
| target.call.U.DRoot | 112 | 54 |
| target.call.U.UExceptionEntry | 1 | 1 |
| target.fallthrough.D.DNonRootEntry | 7 | 7 |
| target.fallthrough.D.DRoot | 286 | 286 |
| target.fallthrough.D.Local | 9793 | 9793 |
| target.fallthrough.U.Local | 27 | 27 |
| target.jcc-fall.D.DNonRootEntry | 1 | 1 |
| target.jcc-fall.D.DRoot | 71 | 71 |
| target.jcc-fall.D.Local | 23574 | 23574 |
| target.jcc-fall.U.Local | 77 | 77 |
| target.jcc.D.DNonRootEntry | 122 | 40 |
| target.jcc.D.DRoot | 580 | 174 |
| target.jcc.D.Local | 22946 | 19146 |
| target.jcc.D.UExceptionEntry | 2 | 2 |
| target.jcc.U.Local | 77 | 58 |
| target.jmp.D.DNonRootEntry | 146 | 21 |
| target.jmp.D.DRoot | 2609 | 623 |
| target.jmp.D.Local | 4896 | 3970 |
| target.jmp.D.UExceptionEntry | 2 | 2 |
| target.jmp.U.DRoot | 2 | 2 |
| target.jmp.U.Local | 14 | 10 |

### Call operands not statically resolved / IAT-shaped

| key | sites | distinct EAs |
|---|---:|---:|
| dyncall.D.dynamic-call | 3018 | 0 |
| dyncall.D.import-reg-nonshell | 367 | 0 |
| dyncall.D.import-reg-shell | 111 | 0 |
| dyncall.D.import-slot-nonshell | 1413 | 0 |
| dyncall.D.import-slot-shell | 354 | 0 |
| dyncall.U.dynamic-call | 27 | 0 |
| dyncall.U.import-reg-nonshell | 2 | 0 |
| dyncall.U.import-reg-shell | 6 | 0 |
| dyncall.U.import-slot-nonshell | 11 | 0 |
| dyncall.U.import-slot-shell | 5 | 0 |

### Indirect jmp sites

| key | sites | distinct EAs |
|---|---:|---:|
| dynjmp.D.dynamic-jmp | 166 | 0 |
| dynjmp.D.import-thunk | 328 | 0 |

### Jump-table / devirt inventory

| key | sites | distinct EAs |
|---|---:|---:|
| jmptab.item.DNonRootEntry | 17 | 16 |
| jmptab.item.DRoot | 58 | 58 |
| jmptab.item.Local | 639 | 578 |
| jmptab.switch.emitted | 65 | 0 |
| jmptab.switch.not-emitted | 5 | 0 |
| jmptab.table.all-local | 46 | 0 |
| jmptab.table.mixed | 19 | 0 |
| jmptab.table.no-local | 5 | 0 |

### Known host / exception entries

| key | sites | distinct EAs |
|---|---:|---:|
| known.U-hook-root-4BA6B0.root.UExceptionRoot | 1 | 1 |
| known.U-hook-root-4BA890.root.UExceptionRoot | 1 | 1 |
| known.U-seh-root-41389A.root.UExceptionRoot | 1 | 1 |
| known.U-seh-root-513B90.root.UExceptionRoot | 1 | 1 |
| known.host-hook-recovery.entry.UExceptionEntry | 1 | 1 |
| known.host-hook-skip-logo.entry.UExceptionEntry | 1 | 1 |
| known.known-seh-continuation-4BB51C.entry.UExceptionEntry | 1 | 1 |
| known.plugin-opcode-init.entry.UExceptionEntry | 1 | 1 |

### Static calls into import thunks

| key | sites | distinct EAs |
|---|---:|---:|
| calltarget.import-thunk.D | 452 | 313 |
| calltarget.import-thunk.U | 14 | 14 |

## Tail candidates (protoTailKindOf rules; sites vs distinct)

| selection | selected roots | droot sites | droot distinct | uref sites | uref distinct | uref classes |
|---|---:|---:|---:|---:|---:|---|
| survivors | 6839 | 2634 | 556 | 428 | 158 | NonRootEntry sites=157 distinct=40; Root sites=270 distinct=117; UExceptionEntry sites=1 distinct=1 |
| target-D-survivors | 6837 | 2632 | 555 | 429 | 159 | NonRootEntry sites=157 distinct=40; Root sites=270 distinct=117; UExceptionEntry sites=2 distinct=2 |
| requested | 8331 | 3549 | 818 | 279 | 61 | NonRootEntry sites=276 distinct=59; UExceptionEntry sites=3 distinct=2 |
| target-D-requested | 8327 | 3546 | 817 | 280 | 62 | NonRootEntry sites=276 distinct=59; UExceptionEntry sites=4 distinct=3 |

Control (1,332 requested / 1,003 survivors):

`c1a-audit: tail survivors selected=1003 droot-sites=16 droot-distinct=13 uref-sites=225 uref-distinct=63`

`c1a-audit: tail survivors uref-class=NonRootEntry sites=110 distinct=13`

`c1a-audit: tail survivors uref-class=Root sites=115 distinct=50`

`c1a-audit: tail target-D-survivors selected=1003 droot-sites=16 droot-distinct=13 uref-sites=225 uref-distinct=63`

`c1a-audit: tail target-D-survivors uref-class=NonRootEntry sites=110 distinct=13`

`c1a-audit: tail target-D-survivors uref-class=Root sites=115 distinct=50`

`c1a-audit: tail requested selected=1332 droot-sites=40 droot-distinct=31 uref-sites=311 uref-distinct=91`

`c1a-audit: tail requested uref-class=NonRootEntry sites=118 distinct=16`

`c1a-audit: tail requested uref-class=Root sites=193 distinct=75`

`c1a-audit: tail target-D-requested selected=1330 droot-sites=40 droot-distinct=31 uref-sites=310 uref-distinct=90`

`c1a-audit: tail target-D-requested uref-class=NonRootEntry sites=118 distinct=16`

`c1a-audit: tail target-D-requested uref-class=Root sites=192 distinct=74`

## N initial (76 distinct non-root D entries)

| EA | owner | reasons |
|---|---|---|
| 0x0040C9BA | 0x0040C9A5 | static-tail |
| 0x0040CA94 | 0x0040CA7F | static-tail |
| 0x00410DBD | 0x00410C00 | static-tail |
| 0x0041152C | 0x0041151B | static-tail |
| 0x0041B69C | 0x0041B688 | static-tail |
| 0x0042A4F9 | 0x0042A4ED | static-tail |
| 0x0042A949 | 0x0042A82C | static-tail |
| 0x0042BD96 | 0x0042BD7A | static-tail |
| 0x0042BD9E | 0x0042BA00 | static-tail |
| 0x0042BDC7 | 0x0042BA00 | static-tail |
| 0x004346EC | 0x004344A0 | call-return |
| 0x0043ED3C | 0x0043ECFB | static-tail |
| 0x0043FEF7 | 0x0043FEB6 | static-tail |
| 0x00440035 | 0x0044001C | static-tail |
| 0x0044046A | 0x00440429 | static-tail |
| 0x00440488 | 0x00440429 | static-tail |
| 0x004419FB | 0x004419C1 | static-tail |
| 0x00441B87 | 0x00441410 | static-tail |
| 0x004420B1 | 0x00442078 | static-tail |
| 0x0044242E | 0x00441E10 | static-tail |
| 0x00443348 | 0x00443301 | static-tail |
| 0x00443A9F | 0x00441E10 | static-tail |
| 0x004444AD | 0x004444A2 | static-tail |
| 0x00445109 | 0x004450FA | static-tail |
| 0x00448FDE | 0x00448050 | jump-table |
| 0x0044914F | 0x00448050 | jump-table |
| 0x004492B4 | 0x00448050 | jump-table |
| 0x0044942F | 0x00448050 | jump-table |
| 0x00449594 | 0x00448050 | jump-table |
| 0x0044959B | 0x00448050 | jump-table |
| 0x0044964D | 0x00448050 | jump-table |
| 0x00449691 | 0x00448050 | jump-table |
| 0x004496D7 | 0x00448050 | jump-table |
| 0x00449718 | 0x00448050 | jump-table |
| 0x00449839 | 0x00448050 | jump-table |
| 0x00449A37 | 0x00448050 | jump-table |
| 0x00449C3D | 0x00448050 | jump-table |
| 0x00449E39 | 0x00448050 | jump-table |
| 0x0044A041 | 0x00448050 | jump-table |
| 0x0044A175 | 0x00448050 | jump-table |
| 0x00454536 | 0x0045452C | static-tail |
| 0x0046EC69 | 0x0046EC4B | static-tail |
| 0x00473E44 | 0x00473630 | static-tail |
| 0x00474295 | 0x00474277 | static-tail |
| 0x0047AB88 | 0x0047AB73 | static-tail |
| 0x00481C26 | 0x00481BD0 | static-tail |
| 0x0048485C | 0x0048485A | static-tail |
| 0x00495479 | 0x00495250 | static-tail |
| 0x0049F12F | 0x0049F020 | static-tail |
| 0x0049F6EA | 0x0049F6E5 | static-tail |
| 0x004AA534 | 0x004AA51F | static-tail |
| 0x004AA61A | 0x004AA605 | static-tail |
| 0x004B3F59 | 0x004B3F50 | static-tail |
| 0x004B3F60 | 0x004B3F50 | static-tail |
| 0x004B3F6B | 0x004B3F50 | static-tail |
| 0x004BA0C7 | 0x004BA0BE | static-tail |
| 0x004C7723 | 0x004C7220 | static-tail |
| 0x004C7D8E | 0x004C78F4 | static-tail |
| 0x004C7E1B | 0x004C78F4 | static-tail |
| 0x004CA549 | 0x004CA280 | static-tail |
| 0x004E75DC | 0x004E7530 | static-tail |
| 0x004E77B3 | 0x004E7698 | static-tail |
| 0x004E7A34 | 0x004E7960 | static-tail |
| 0x004EB7E8 | 0x004EB7E3 | static-tail |
| 0x004EDBCE | 0x004EDBB4 | static-tail |
| 0x004EE4BE | 0x004EE4B5 | static-tail |
| 0x004EF54B | 0x004EF517 | static-tail |
| 0x004EF7FA | 0x004EF7F4 | static-tail |
| 0x004EFA27 | 0x004EF994 | static-tail |
| 0x004F02BA | 0x004F02B2 | static-tail |
| 0x004F9019 | 0x004F8434 | static-tail |
| 0x00509B01 | 0x00509AFC | static-tail |
| 0x0050C319 | 0x0050C314 | static-tail |
| 0x0050C764 | 0x0050C75F | static-tail |
| 0x0050CA11 | 0x0050CA0C | static-tail |
| 0x005124C6 | 0x005124C1 | static-tail |

N rows in log: 76

`c1a-audit: N-initial distinct-main-needs=76 distinct-extra-needs=0`

`c1a-audit: N-reason static-tail distinct-eas=59 reason-hits=276`

`c1a-audit: N-reason static-call distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason call-return distinct-eas=1 reason-hits=1`

`c1a-audit: N-reason jump-table distinct-eas=16 reason-hits=17`

`c1a-audit: N-reason known-external distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason nonentry-block distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason jmptab-nonentry distinct-eas=0 reason-hits=0`

`c1a-audit: N-reason unknown-target distinct-eas=0 reason-hits=0`

`c1a-audit: promotion-sim baseline components=8331 (initial=8331) D-roots=8327 U-entries=168 N=76 folded-components=578`

`c1a-audit: promotion round=1 promoted-cumulative=76 components=8407 D-roots=8403 U-entries=168 N-after-round=2 folded-components=549`

`c1a-audit: promotion round=1 new-N-ea 0x004E75E4 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=1 new-N-ea 0x004E7A47 owner=0x004E7960 reasons=static-tail`

`c1a-audit: promotion round=2 promoted-cumulative=78 components=8409 D-roots=8405 U-entries=168 N-after-round=1 folded-components=547`

`c1a-audit: promotion round=2 new-N-ea 0x004E75EC owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=3 promoted-cumulative=79 components=8410 D-roots=8406 U-entries=168 N-after-round=1 folded-components=546`

`c1a-audit: promotion round=3 new-N-ea 0x004E75F4 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=4 promoted-cumulative=80 components=8411 D-roots=8407 U-entries=168 N-after-round=1 folded-components=545`

`c1a-audit: promotion round=4 new-N-ea 0x004E75FC owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=5 promoted-cumulative=81 components=8412 D-roots=8408 U-entries=168 N-after-round=1 folded-components=544`

`c1a-audit: promotion round=5 new-N-ea 0x004E7604 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=6 promoted-cumulative=82 components=8413 D-roots=8409 U-entries=168 N-after-round=1 folded-components=543`

`c1a-audit: promotion round=6 new-N-ea 0x004E7617 owner=0x004E7530 reasons=static-tail`

`c1a-audit: promotion round=7 promoted-cumulative=83 components=8414 D-roots=8410 U-entries=168 N-after-round=0 folded-components=542`

`c1a-audit: promotion-sim result fixed-point=yes promoted-total=83 sim-rounds=7 components=8414 D-roots=8410 U-entries=168 expected-table-rows=8578 remaining-N=0`

## Known callback EAs (51 = 2 already-D + 49 remaining)

| EA | producer/role | component root | root origin | entries | closure-root | T0 probe result | skip reason | U exception |
|---|---|---|---|---:|---|---|---|---|
| 0x0045EAC0 | font EnumFontFamiliesExA | yes | closure-root | 6 | yes | eligible | - | no |
| 0x004B92F0 | WndProc / DispatchMessageA | yes | closure-root | 146 | yes | eligible | - | no |
| 0x0043BEA0 | DDraw EnumDisplayModes | yes | soft-jmptab | 1 | no | eligible | - | no |
| 0x004D5E40 | winmm timeSetEvent fptc | yes | soft-jmptab | 2 | no | eligible | - | no |
| 0x004F80E0 | locale EnumSystemLocalesA | yes | soft-jmptab | 8 | no | skip | proto-dabi v13 S5: call site 0x4F8124 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004F8124 | no |
| 0x0047A1B0 | mesh CreateFrame | yes | soft-data | 3 | no | eligible | - | no |
| 0x0047A620 | mesh CreateMeshContainer | yes | soft-data | 3 | no | eligible | - | no |
| 0x00479290 | mesh DestroyFrame | yes | soft-data | 3 | no | eligible | - | no |
| 0x0047A220 | mesh DestroyContainer | yes | soft-data | 3 | no | eligible | - | no |
| 0x004D23F0 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D2410 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x00487BC0 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x004CFCF0 | dshow renderer | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D5780 | dshow renderer | yes | soft-data | 12 | no | skip | proto-dabi v13 S5: call site 0x4D57AF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D57AF | no |
| 0x004D5860 | dshow renderer | yes | soft-data | 13 | no | skip | proto-dabi v13 S5: call site 0x4D5890 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D5890 | no |
| 0x004D5980 | dshow renderer | yes | soft-data | 13 | no | skip | proto-dabi v13 S5: call site 0x4D59B0 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D59B0 | no |
| 0x004D3BB0 | dshow renderer | yes | soft-data | 2 | no | eligible | - | no |
| 0x004CFD60 | dshow renderer | yes | soft-data | 5 | no | skip | proto-dabi v13 S5: call site 0x4CFD8F matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFD8F | no |
| 0x004D30A0 | dshow renderer | yes | soft-data | 3 | no | eligible | - | no |
| 0x004D02B0 | dshow renderer | yes | soft-data | 9 | no | skip | proto-dabi v13 S5: call site 0x4D02DF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D02DF | no |
| 0x004CFE70 | dshow source | yes | soft-data | 6 | no | skip | proto-dabi v13 S5: call site 0x4CFEA2 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFEA2 | no |
| 0x004CFF20 | dshow source | yes | soft-data | 7 | no | skip | proto-dabi v13 S5: call site 0x4CFF52 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004CFF52 | no |
| 0x004CFFF0 | dshow source | yes | soft-data | 2 | no | skip | proto-dabi v13 S5: call site 0x4D0022 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D0022 | no |
| 0x004CFD30 | dshow source | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D2C70 | dshow IPin | yes | soft-data | 8 | no | skip | proto-dabi v13 S5: call site 0x4D2CBF matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D2CBF | no |
| 0x004D0D00 | dshow IPin | yes | soft-data | 15 | no | skip | proto-dabi v13 S5: call site 0x4D0D55 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D0D55 | no |
| 0x004D1060 | dshow IPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D55E0 | dshow IMemInputPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D5610 | dshow IMemInputPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D5600 | dshow IMemInputPin | yes | soft-data | 1 | no | eligible | - | no |
| 0x004D1250 | dshow IMemInputPin | yes | soft-data | 6 | no | skip | proto-dabi v13 S5: call site 0x4D129E matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D129E | no |
| 0x004D1310 | dshow IMemInputPin | yes | soft-data | 5 | no | skip | proto-dabi v13 S5: call site 0x4D135F matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D135F | no |
| 0x004D4730 | dshow IMemInputPin | yes | soft-data | 8 | no | skip | proto-dabi v13 S5: call site 0x4D4781 matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D4781 | no |
| 0x00402970 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x00402990 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D6E20 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x00402C70 | dshow IAsyncReader | yes | soft-data | 13 | no | eligible | - | no |
| 0x00402DA0 | dshow IAsyncReader | yes | soft-data | 10 | no | eligible | - | no |
| 0x00403030 | dshow IAsyncReader | yes | soft-data | 3 | no | eligible | - | no |
| 0x00402EE0 | dshow IAsyncReader | yes | soft-data | 11 | no | eligible | - | no |
| 0x00403090 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004030C0 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004030E0 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x00403100 | dshow IAsyncReader | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D0460 | dshow CEnumPins | yes | soft-data | 4 | no | eligible | - | no |
| 0x004D04C0 | dshow CEnumPins | yes | soft-data | 2 | no | skip | proto-dabi v13 S5: call site 0x4D04CA matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D04CA | no |
| 0x004D04E0 | dshow CEnumPins | yes | soft-data | 3 | no | skip | proto-dabi v13 S5: call site 0x4D04EC matches no migrated shape (shim shell / D->D / HANDOFF) @ 0x004D04EC | no |
| 0x004D2920 | dshow CEnumPins | yes | soft-data | 7 | no | eligible | - | no |
| 0x004D0510 | dshow CEnumPins | yes | soft-data | 2 | no | eligible | - | no |
| 0x004D0560 | dshow CEnumPins | yes | soft-data | 4 | no | eligible | - | no |
| 0x004D2870 | dshow CEnumPins | yes | soft-data | 4 | no | eligible | - | no |

`{"total":51,"roots":51,"nonRoots":0,"eligible":35,"skip":16,"u":0}`

## C1 dependency summary (audit-all)

| dependency key | sites | distinct |
|---|---:|---:|
| edge call src=D target=DRoot | 19966 | 3544 |
| edge call src=D target=UExceptionEntry | 1 | 1 |
| edge call src=D target=Local | 13 | 11 |
| edge call src=U target=DRoot | 112 | 54 |
| edge call src=U target=UExceptionEntry | 1 | 1 |
| edge call-return src=D target=DRoot | 135 | 135 |
| edge call-return src=D target=DNonRootEntry | 1 | 1 |
| edge call-return src=D target=Local | 25101 | 25101 |
| edge call-return src=D target=Dropped | 6 | 6 |
| edge call-return src=U target=Local | 164 | 164 |
| edge jmp src=D target=DRoot | 2609 | 623 |
| edge jmp src=D target=UExceptionEntry | 2 | 2 |
| edge jmp src=D target=DNonRootEntry | 146 | 21 |
| edge jmp src=D target=Local | 4896 | 3970 |
| edge jmp src=U target=DRoot | 2 | 2 |
| edge jmp src=U target=Local | 14 | 10 |
| edge jcc src=D target=DRoot | 580 | 174 |
| edge jcc src=D target=UExceptionEntry | 2 | 2 |
| edge jcc src=D target=DNonRootEntry | 122 | 40 |
| edge jcc src=D target=Local | 22946 | 19146 |
| edge jcc src=U target=Local | 77 | 58 |
| edge jcc-fall src=D target=DRoot | 71 | 71 |
| edge jcc-fall src=D target=DNonRootEntry | 1 | 1 |
| edge jcc-fall src=D target=Local | 23574 | 23574 |
| edge jcc-fall src=U target=Local | 77 | 77 |
| edge fallthrough src=D target=DRoot | 286 | 286 |
| edge fallthrough src=D target=DNonRootEntry | 7 | 7 |
| edge fallthrough src=D target=Local | 9793 | 9793 |
| edge fallthrough src=U target=Local | 27 | 27 |
| calltarget import-thunk.D | 452 | 313 |
| calltarget import-thunk.U | 14 | 14 |
| dyncall D.dynamic-call | 3018 | - |
| dyncall D.import-reg-nonshell | 367 | - |
| dyncall D.import-reg-shell | 111 | - |
| dyncall D.import-slot-nonshell | 1413 | - |
| dyncall D.import-slot-shell | 354 | - |
| dyncall U.dynamic-call | 27 | - |
| dyncall U.import-reg-nonshell | 2 | - |
| dyncall U.import-reg-shell | 6 | - |
| dyncall U.import-slot-nonshell | 11 | - |
| dyncall U.import-slot-shell | 5 | - |
| dynjmp D.dynamic-jmp | 166 | - |
| dynjmp D.import-thunk | 328 | - |
| jmptab jmptab.item.DNonRootEntry | 17 | 16 |
| jmptab jmptab.item.DRoot | 58 | 58 |
| jmptab jmptab.item.Local | 639 | 578 |
| jmptab jmptab.switch.emitted | 65 | 0 |
| jmptab jmptab.switch.not-emitted | 5 | 0 |
| jmptab jmptab.table.all-local | 46 | 0 |
| jmptab jmptab.table.mixed | 19 | 0 |
| jmptab jmptab.table.no-local | 5 | 0 |

`c1a-audit: dep-import-thunks roots=328 slot-in-shell=98 slot-not-in-shell=230 shim-shell-slots=48`

`c1a-audit: dep-jmptab-summary tables=70 all-local=46 mixed=19 no-local=5 switch-emitted=65 switch-not-emitted=5 items=714 nonlocal-items=75 distinct-nonlocal=74 D21-added=6 folded-components=578`

## Raw audit summary lines


`c1a-audit: role-def: soft-root-component-internal/promoted/closure = entry is a non-root entry inside a component whose root came from that origin; u-exception-component-entry = any entry of the 4 U components; host-hook/plugin-init/known-seh = EA in the generator's explicit policy set`

`c1a-audit: entry-origin-limits: runtime call/jmp targets (value on reg/stack/table), runtime SEH handler/transfer EAs from the exception chain, runtime shim stub EAs, and callbacks not in the known static set cannot be determined from generator data alone; the callback list is reported separately in the C1a report (not guessed from labels).`

`c1a-audit: selection requested=8331 (all-component-roots) probe-survivors=6839 target-D-requested=8327 target-D-survivors=6837 components=8331`

`c1a-audit: components total=8331 D-components=8327 U-components=4 entries=34161 non-root=25830 D-non-root=25666 U-entries=168`

`c1a-audit: check entries-union=34161 dispatch-entries=34161 OK; N-subset-of-entries=OK`

`c1a-audit: done`


