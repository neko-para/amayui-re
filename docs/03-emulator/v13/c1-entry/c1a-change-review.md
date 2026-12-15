# C1a change review — diagnostic-only entry-origin / external-target audit

> 入库后记（2026-12-16）：独立复审结论 ACCEPT；复审后仅修正了报告中的回调 split 勘误（2 closure / 3 soft-jmptab / 46 soft-data）并补 HANDOFF continuation 未枚举的残余说明，代码无改动；实现提交 `415773cf`。

- Reviewer: `c1a-change-review` (independent, not the implementer; no product-code edits, no commit)
- Date: 2026-12-16 (Asia/Shanghai)
- Reviewed tree: `E:\Projects\amayui-re-dev` uncommitted diff on HEAD `d4b71549`; main `E:\Projects\amayui-re` clean at `d4b71549`.
- Reviewed change: 3 files, `+1,140/-0` (`src/gen/lift_gen.cpp`, `src/gen/lift_gen_emit.cpp`, `src/gen/lift_gen_emit.h`).
- Inputs: `.tmp/v13-c1a/report.md`, `analysis-tables.md`, `analyze-c1a.mjs`, `audit-all.log`, `audit-1332.log`, `probe-all.log`, `probe-sanity-1332.log`, `golden_new.ll`; `docs/03-emulator/v13/c1-entry/design.md` + `design-review.md`; `docs/03-emulator/v13/cb-target/t0.md` and its logged artifacts.

## Verdict

**ACCEPT (code / diagnostic behavior). No product-code fix is required.**

The change is genuinely diagnostic-only, the audit counts and the N / promotion fixed point are reproducible, and I found no selection/closure/table/dispatch/default-output regression. I independently rebuilt the generator, regenerated the golden output, and reran the control audit; results match the implementer's claims.

**One report-text erratum must be fixed before the report is cited (not a code blocker):** §5.5 at `report.md:355` says the 51 callbacks split into 2 closure / **2** soft-jmptab / **47** soft-data. The audit data says **2 closure / 3 soft-jmptab / 46 soft-data**; `0x004F80E0` (locale EnumSystemLocalesA) is a `soft-jmptab` root (`audit-all.log` root-origin line; the report's own Appendix A at `report.md:831` already says `soft-jmptab`). The "all callbacks are roots / N contribution 0" conclusion is unaffected. Non-blocking recommendations are in §8.

---

## 1. Diagnostic-only / default-path verification

Facts (dev line numbers):

- New CLI flag is parsed at `lift_gen.cpp:5731-5734`: `--c1a-audit` sets `opt.c1a_audit = true` **and** `opt.proto_dabi_probe_only = true`. Default `c1a_audit=false` is at `lift_gen.cpp:407`; help text at `lift_gen.cpp:471-474`.
- The C1a report is emitted only inside the existing T0 probe-only branch, after `reportProtoDabiProbe`, before `return 0`: `lift_gen.cpp:6579-6586`. The comment states this is before any `.ll` / split / pin / table / `unsupported.txt` write (`lift_gen.cpp:6575-6578`).
- Audit code only computes on locals and prints. It does not write selection/closure/pin/table/dispatch files. The promotion simulation operates on a copy of `components` and local `JumpTableStats` (`simulateC1aPartition`, `lift_gen.cpp:4872-5023`); `reportC1aAudit` takes `const BuildRun&` (`lift_gen.cpp:5227`).
- `git grep` shows `c1a-audit` / `c1a_audit` only in the three generator files; it is not wired into CMake, tests, or product selection.
- Probe survivor state: `GenEmitStats::proto_dabi_probe_survivors` declared at `lift_gen_emit.h:372`; filled only in the probe-only return path at `lift_gen_emit.cpp:11815-11819`. Default mode does not fill it and does not execute the probe return.
- Diagnostic snapshot fields (`soft_roots_call`, `soft_roots_store/data/jumptab/item`, `explorer_entries`) are captured unconditionally in `buildAll` at `lift_gen.cpp:2995-3000` (fields at `:2888-2894`). The folded-item map is recorded unconditionally at `lift_gen.cpp:2811` and read at `:5064-5066`. **These add a little memory/time to default generator runs but do not alter selection, IR, or any output; they are not a silent product risk.**
- Golden default output (independent rerun): generator command same as `report.md:2.6` with `--out` into `.tmp/v13-c1a/change-review/`; exit 0; output SHA-256 `C883C69FBD7E297EDDFB712CB6B26E677D40D2E7C15A077BB69907130ECFBE23` = `dev/apps/emulator-lift/out/aot/golden_gen.ll` (57,368 B).
- `out/aot` product artifacts: compared all 30 files against `baseline-out-aot.json` before and after review runs: **30 base / 30 current / 0 changed / 0 missing / 0 extra**.
- T0 consistency (log hash verification): `probe-all.log` SHA-256 `41D50552…F8AE6` = T0 `all-components.log`; `probe-sanity-1332.log` SHA-256 `F639C9AB…F6332D` = T0 `sanity-1332.log`.
- Control audit (independent rerun): exit 0; 9,945 lines; SHA-256 `CE2C49F97B25723ADEE1747E4AED7B1BC0F7FBB0502CD4FAFC3B251EAF6C4206` **byte-identical** to implementer `audit-1332.log`; reproduces `specialized=1003 skipped=329 of 1332`, `uref-sites=225`.
- Build (independent, cap 4): `cmake --build ... --target emulator-lift-gen --parallel 4` exit 0 (17 steps, `review-build-gen.log`). This touched only gitignored build outputs, not `out/aot`.

Conclusion: diagnostic-only and default-output behavior hold as claimed. One minor wording caveat: default runs do the extra snapshot bookkeeping described above; if "default path not affected" is meant literally as "zero extra work", those captures could be gated behind the probe/c1a flag, but this is not required for correctness and is not guard-worthy.

---

## 2. Entry-origin histogram (all 8,331 components / 34,161 entries)

Source-definition check:

- The four actual entry-creation sources are root, call-return, D21 (`addJumpTableEntries`), and folded `JumpTableItem` entries (`foldJumpTableCaseRoots`, merge at `lift_gen.cpp:2807-2816`). Explorer adds every call's resume EA to `entries_` at `lift_gen.cpp:1417-1432`; blocks end at control flow (`GenBlock::terminated`, `lift_gen_emit.h:34`), so the audit's "block ends in Call" rule (`lift_gen.cpp:5053-5054`) matches the source.
- The audit additionally reports static `jmp` and `jcc`/fallthrough targets as "origin flags" (`lift_gen.cpp:5052-5059`). Those are **leader/static-edge flags, not entry-creation origins** (`Explorer` inserts jcc/jmp targets into leaders, not entries, `lift_gen.cpp:1439-1456`). They are valid auxiliary flags and the report labels them as flags with overlap; see the "primary origin" caveat below.
- Flag computation (`reportC1aEntryOrigins`, `lift_gen.cpp:5037-5225`) is set-based; overlap is handled per EA. `origin-basis`, `origin-flag`, overlap histogram, primary, root-origin, role flags are printed at `lift_gen.cpp:5147-5205`.

Counts verified from `audit-all.log` (and identical in `audit-1332.log`, confirming selection-independence):

| flag | entries / distinct EAs |
|---|---:|
| component-root | 8,331 |
| call-return | 25,401 |
| static-jcc-fallthrough | 2,452 |
| static-jmp | 958 |
| jump-table-d21 | 6 |
| folded-jump-table-item | 1,287 |

- Overlap histogram: `1=30,340, 2=3,379, 3=431, 4=11`; no 0-flag entries. Sum of flag counts = 38,435; sum of overlap histogram counts = 34,161 = component-entries-sum = unique EAs = dispatch entries. Invariant holds; `check entries-union=34161 dispatch-entries=34161 OK` (`lift_gen.cpp:5567`).
- Primary precedence (as implemented): root 8,331; call-return 25,254; static-jcc-fallthrough 101; static-jmp 1; jump-table-d21 0; folded 474; other 0. **Definition note:** because jcc/jmp are not entry origins but are placed above D21/folded in the precedence, "primary" is not a causal origin split (D21's 6 entries and part of the folded entries are hidden under edge flags). All four actual origin flags are separately reported, and the report states the precedence, so the data is recoverable; I would not call this a defect, but consumers should use the overlap-aware flags, not "primary", for origin accounting.
- Root origin (live component roots): closure 1,332; promoted 473; soft-call 2,579; soft-data 2,832; soft-jmptab 663; soft-store 452; soft-jmptab-item 0; sum 8,331. The 0 item rows are all folded.
- Role flags: closure-internal 6,537; soft-root-internal 17,726; promoted-internal 1,567; sum = 25,830 non-root entries. U-exception entries 168; host-hook 2; plugin-init 1; known-SEH 3. U exception components: 5 + 3 + 17 + 143 = 168 (`audit-all.log`).
- `473 promoted roots` is source-consistent: soft roots are inserted into Explorer `entries_` (`lift_gen.cpp:1842`) and closure roots are entries, while partition stops at entries/root set (`lift_gen.cpp:2572`, `:2587`), so the promoted set is disjoint from closure/soft; the 473 "promoted" root-origin count equals the generator's promotion set size. (This is source-reasoning + histogram; the audit does not directly print `run.part.promoted.size()`.)

No unsupported origin category appears; no 0-flag entries.

---

## 3. External-target inventory and the old `candidates-uref=225`

Classification (`c1aClassOf`, `lift_gen.cpp:4551-4561`) matches the reported definitions/order: U exception entry → D root → D non-root entry → shim pointer range → dropped → other-component block → unknown. `Local` is tested first as "target is a block of the source component". Static calls scan all call instructions (`lift_gen.cpp:4630-4660`); control-flow edges use the last instruction (`:4657-4695`). Jump-table and known-host handling are at `:4700-4788`.

Verified from `audit-all.log`:

- Static edges match `report.md:5.1` exactly; no `ShimStub`, `Dropped` (except call-return 6), `OtherCompBlock`, or `Unknown` static target classes; **0 static call targets to D non-root entries**.
- Dynamic/JMP/import: D `dynamic-call` 3,018; D `dynamic-jmp` 166; U `dynamic-call` 27; no U dynamic-jmp; import thunk roots 328 = 98 in-shell / 230 not; 48 shell slots; static calls into thunks D 452/313, U 14/14; IAT-shaped sites match `report.md:5.2`.
- Jump tables: 70 tables (46 all-local / 19 mixed / 5 no-local), 65 switches emitted / 5 not, 714 items, 75 non-local items / 74 distinct, D21-added 6, folded components 578 (`dep-jmptab-summary`).
- The prior `candidates-uref=225` is correctly interpreted as a **site count** under the control selection: independent rerun gives `selected=1003 uref-sites=225 uref-distinct=63`, classes `NonRootEntry 110 sites / 13 distinct` and `Root 115 sites / 50 distinct`. Under all-component requested selection: 279/61 (`NonRootEntry 276/59`, `UExceptionEntry 3/2`); target-D requested: 280/62 (`276/59`, `4/3`); survivors 428/158 and target-D survivors 429/159. All match the report tables.
- Callback N contribution is 0: I parsed the audit's 8,331 `root-origin root=` lines against T0's 51-EA callback list. **All 51 are component roots, 0 non-roots, 0 U exceptions**; no N EA overlaps the callback list. (The report's callback-origin breakdown is wrong — see erratum above; the rootness/N conclusion is right.)
- Known host/SEH entries: all 8 known EAs (4 U roots + 0x4BA718 / 0x4BAA33 / 0x4BB412 / 0x4BB51C) are in the four U components; none is a D non-root entry.

---

## 4. N and promotion fixed point

N definition and implementation (`computeC1aFacts`, `lift_gen.cpp:4563-4789`):

- N reasons implemented: `static-tail` (non-local static jmp/jcc/jcc-fall/fallthrough to D non-root), `static-call`, `call-return`, `jump-table` (item is D non-root and not covered by an emitted switch), `known-external`; extra-only categories `nonentry-block`, `jmptab-nonentry`, `unknown-target` are reported separately (`lift_gen.cpp:4677-4695`, `:4720-4780`).
- N is a per-EA map of reason sets (`C1aFacts::n_reasons`), dedup via `nSet` (`lift_gen.cpp:4528-4543`), so multi-reason EAs count once in the union. The union and sum are consistent.

Verified from `audit-all.log`:

- Initial N = **76** distinct EAs: static-tail 59 (276 hits = jmp 146 + jcc 122 + jcc-fall 1 + fallthrough 7), call-return 1 (`0x004346EC`, owner `0x004344A0`), jump-table 16 (owner `0x00448050`, 17 hits); static-call 0; known-external 0; extras 0.
- Baseline simulation (no promotion seed): `components=8331 D-roots=8327 U-entries=168 N=76 folded-components=578` — exact initial reproduction.
- Fixed point: 7 rounds, 83 promoted EAs, components **8,414**, D roots **8,410**, U entries **168**, expected table rows **8,578 = 8,495 + 83**, remaining N = 0. Round table matches `report.md:6.2`:
  - round 1: promoted 76, components 8,407, N after = 2 (new `0x4E75E4`, `0x4E7A47`)
  - round 2: promoted 78, components 8,409, N after = 1 (`0x4E75EC`)
  - rounds 3–7: 79→83 cumulative, components 8,410→8,414, N drops 0x4E75F4 / FC / 04 / 617, N after = 1 then 0
- Folded components drop 578 → 542 (-36); promoted EAs that were folded item roots become durable roots: 36. Net components 8,331 + 83.
- No double counting: `n_main` union is 76; the loop promotes only the current `next` set into `promoted_total` (a set), cumulative increments by exactly prior N. The 7 additional EAs are new cross-component static targets created by splitting, not duplicates. Extra needs are separate and zero.

Logic/assumptions check:

- The simulation mirrors the real partition loop (`partitionComponents`, `lift_gen.cpp:2508-2716`): root set = closure ∪ soft ∪ promoted; `all_entries` = Explorer entries ∪ promoted; claim/conflict, uncovered promotion, unbuildable drop, and `addJumpTableEntries` converge the same way (`simulateC1aPartition`, `lift_gen.cpp:4872-5023`). Differences are intentional and reported: fixed blocks/S1/soft-root/Explorer-entry inputs, and promoted seeds excluded from `item_roots` so fold cannot re-merge them (`lift_gen.cpp:5012-5013`).
- **What is promoted:** only N main-reason EAs. **What is not promoted:** runtime dynamic call/jmp targets, runtime SEH handler/Transfer EAs, runtime shim-stub EAs, callbacks outside the known 51, and the extra non-entry/unknown classes (0 today). These remain loud-stop / lookup-ladder risks for C1b, as `report.md:10` says.
- **No product state is changed** by the simulation: it runs on copies and only prints; the whole audit returns before artifact writes. The rerun control audit confirms `out/aot` stayed 30/30 unchanged.
- Two assumptions worth carrying into C1b: (a) "promoted roots durable" requires C1b to exclude promoted seeds from jump-table-item folding; if C1b only adds partition root seeds without that exclusion, the 36 item-root promotions could re-fold and the expected row/component counts would change. The report states this assumption (`report.md:3.4`, `:6.2`), so it is acknowledged, not hidden. (b) Baseline reproduction is printed but not hard-asserted (`lift_gen.cpp:5496-5503`); it matched, and for a diagnostic that is acceptable, but a mismatch would not fail the tool.

Additional gap (report-level, not a code blocker): the report does not explicitly name the `@lift_call_guest_sync` / `@lift_proto_step` HANDOFF continuation target set. Known sync caller callees (the 51 callbacks) are all roots, and the general static call-return / dynamic inventories cover the same target classes, but design-review M4 treated this as a hard C1a/C1b prerequisite. I recommend adding one sentence to §10 saying the sync continuation targets are covered only by the static/dynamic inventories plus known callback roots, and that any non-root target not in N/promotion would `sync_lost` after shrink.

---

## 5. C1 dependency counts and support/contradiction for the C1 design

Verified from `audit-all.log` / `report.md:7` and matching the report:

| dependency | count | match |
|---|---|---|
| local D call-return sites (BAIL/resume surface) | 25,101 sites / 25,101 distinct | yes |
| D call-return → D root (root-resume tail transfer surface) | 135 / 135 | yes |
| D dynamic-call sites (non-IAT-shaped) | 3,018 | yes |
| D dynamic-jmp sites | 166 | yes |
| import thunk roots | 328 (98 shell / 230 not) | yes |
| jump tables | 70 (46 all-local / 19 mixed / 5 no-local) | yes |
| switches emitted / not | 65 / 5 | yes |
| D21-added entries | 6 | yes |
| folded item components | 578 | yes |
| U exception components / entries | 4 / 168 | yes |

Interpretation:

- 25,101 local call-return sites and 135 D-root call-return sites support the design's two resume mechanisms (local BAIL/resume matching, root-resume tail transfer). **Precision note:** 25,101 is all local call-return sites across all call operand kinds, not only D→D calls; the report's wording ("BAIL/resume matching surface", `report.md:7.1`) is broad but the count is the correct local-resume surface.
- 3,018 dynamic-call / 166 dynamic-jmp / 328 import-thunk-root counts support design-review M2: the dynamic ladder must cover import thunks/shim stubs and the non-shell import sites are S5 blockers, not dynamic targets. Counts match.
- Jump-table data support M5's remaining concern (nonlocal items) but **contradict M5's premise** that mixed tables do not emit switches. The actual code checks `protoDevirtCases` over the folded local-case list, not all table items (`lift_gen_emit.cpp:5044-5049`, `:6369-6378`; fold local cases at `lift_gen.cpp:2817-2836`), and the audit correctly counts 65 emitted (46 all-local + 19 mixed) / 5 no-local. The report's statement at `report.md:5.3` is correct; `design-review.md` M5's "mixed tables do not emit" wording should be corrected in C1b documentation. The remaining M5 issue is the nonlocal table items (75 sites / 74 distinct; 58 distinct D roots + 16 distinct D non-root entries) and the 5 no-local tables' default path; the 16 D-non-root items are exactly what N jump-table captures.
- 6 D21 / 578 folded entries support treating local jump-table/folded entries as local labels; 4 U / 168 entries support the explicit exception policy. These do not change the C1a conclusion.

---

## 6. Independent verification vs log-based claims

Performed by reviewer (not just read from the report):

- Rebuilt `emulator-lift-gen` with `--parallel 4` / `CMAKE_BUILD_PARALLEL_LEVEL=4`: exit 0, 17 steps (`change-review/review-build-gen.log`).
- Regenerated golden default output into `.tmp/v13-c1a/change-review/golden-review.ll`: exit 0, SHA-256 matches `dev out/aot/golden_gen.ll` (`C883…FBE23`).
- Reran the control audit (`--c1a-audit --proto-dabi-file closure.txt`, same flags as `report.md:2.5`): exit 0; output byte-identical to `audit-1332.log` (`CE2C…4206`, 9,945 lines), including 1003/329 and 225.
- Re-hashed `out/aot`: 30/30 against baseline, 0 changed/missing/extra (before and after runs).
- Verified T0 log hashes (`probe-all.log`, `probe-sanity-1332.log`) against committed T0 logs.
- Verified the 51 callback roots independently from the audit's `root-origin root=` lines (all roots; origin split 2 closure / 3 soft-jmptab / 46 soft-data; 0 U).
- Cross-checked the implementer's `analysis-tables.md` callback origin table and `report.md` claim; found the §5.5 discrepancy.

Log-based only (not re-run by reviewer):

- The full all-component `--c1a-audit` run (`audit-all.log`) and all-component probe (`probe-all.log`). These are 8,331-component runs; I did not rerun them (cost), per the review instruction. The all-component probe log hash equals T0's committed `all-components.log`, and all counts in the report match the log lines; the control audit rerun independently exercised the code path.
- No full CTest, `pnpm test`, `pnpm verify`, or `pnpm test:mutation` was run (per task/AGENTS §18).

Commands/logs are under `E:\Projects\amayui-re\.tmp\v13-c1a\change-review\` (`review-build-gen.log`, `review-golden.log`, `review-audit-1332.log`, `golden-review.ll`, `dev-diff.patch`, `final-state.txt`).

---

## 7. Guard / test decision

- No new CTest or mutation entry is appropriate for C1a. This is a read-only diagnostic / measurement surface; it does not change guest-visible semantics, emitted IR, selection, pins, or tables. The AGENTS §5.3 / §10 / §16 three-question threshold is not met, and AGENTS §16 explicitly says reading/diagnostic/statistical/attribution guards do not get mutation entries.
- No silent product risk needs a new guard for this change: default golden hash, the 30-file `out/aot` manifest, and the T0 probe log hash all hold; the audit path returns before any artifact write. If a future change makes the diagnostic feed product selection (C1b), a shape/selection guard becomes appropriate then, not now.
- The unconditional diagnostic bookkeeping in the default path is a small cost, not a semantic risk; no guard needed.

---

## 8. Risks / recommendations

1. **Must fix report text (not code):** `report.md:355` callback root-origin split is 2 closure / **3** soft-jmptab / **46** soft-data (add `0x004F80E0`; its audit line is `origin=soft-jmptab u-exception=no entries=8`). The appendix table at `report.md:831` is already correct.
2. **Recommended report addition:** explicitly address `lift_proto_step` / `@lift_call_guest_sync` HANDOFF continuation targets in §10 residual risks (see §4 above), so the C1b precondition from design-review M4 is not silently dropped.
3. **C1b carry-forward:** the simulation's 83-EA fixed point assumes promoted roots are durable (excluded from `item_roots` before fold). C1b's real promotion must implement that exclusion or the expected component/table-row counts (8,414 / 8,578) will not match.
4. **Design-review M5 wording:** the 65/5 emitted-switch count (19 mixed tables emit switches over local cases) contradicts M5's "all table items must be local" premise; correct the M5 note when C1b is documented. The C1a report's count is right.
5. **Diagnostic code duplicates policy data:** C1a hardcodes the four U exception roots and known SEH/host EAs (`lift_gen.cpp:4502-4510`), and the callback list lives in `analyze-c1a.mjs`. That is acceptable for C1a diagnostic-only; C1b's explicit exception table should be the single policy source and the diagnostic should consume it to avoid drift.
6. **Minor code hygiene:** `reportC1aAudit` takes `entry_owner` (`lift_gen.cpp:5231`) but uses `facts.entry_owner`; the main-side parameter is unused. No behavioral effect. The audit could also print `run.part.promoted.size()` directly to remove any doubt about the 473 figure (I verified it indirectly via the root-origin histogram + source disjointness).
7. Remaining residuals (already in report): runtime dynamic targets, runtime SEH handler/Transfer EAs, runtime shim stubs, unknown callbacks, and the simulation's fixed blocks/S1 assumptions. None is a C1a correctness defect; all are C1b dependencies.

---

## 9. Final state

- `git -C E:\Projects\amayui-re status --porcelain`: clean.
- `git -C E:\Projects\amayui-re-dev status --porcelain`: exactly the three expected files modified (`lift_gen.cpp`, `lift_gen_emit.cpp`, `lift_gen_emit.h`), no untracked files.
- Both trees at HEAD `d4b71549cb3c5bc56113118f67329e1f51a565ea`.
- Dev `out`: `LIFT_AOT_SPLIT=8`, `LIFT_AOT_PROTO_DABI` empty (OFF); pin `ROOTS=1332`, `ENTRIES=34161`, `FUNCTIONS=8331`.
- `out/aot`: all 30 files match the pre-change baseline manifest (0 changed / 0 missing / 0 extra); no `.ll`/pin/table/dispatch artifact changed.
- No mutation journals in either tree (`tmp/mutate-check/journal.json` absent); no backup/`.orig`/`.rej` leftovers found; no `aot/closure.txt`, docs, requirements, AGENTS, CTX, corpus, or saves changed.
- Reviewer build only refreshed gitignored `out/` generator objects/exe; `out/aot` product artifacts remain unchanged.
