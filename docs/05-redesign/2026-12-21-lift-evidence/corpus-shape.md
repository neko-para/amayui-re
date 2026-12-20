# AGE x86→C++ lift — preliminary corpus-shape evaluation (P0 one-off, read-only)

> Date/HEAD: 2026-12-21 (Asia/Shanghai), branch `main`, HEAD `6a889a405c5ded8a8022be10298708d25c9bf4f2`.
> Revision note (user clarification, 2026-12-21): manual handling is **local instruction/form replacement inside an auto-generated function**, not whole-function hand-writing. Primary coverage is therefore **instruction/form-level auto coverage**, reported together with function-level splits: fully auto / contains local manual replacements / whole-function manual-or-fail. The concrete manual-code contract is deliberately deferred; this report does not design it.
> Worktree at measurement start had pre-existing modified/untracked docs (`apps/age-engine/README.md`, `apps/age-engine/IMPLEMENTATION_STATUS.md`, `docs/05-redesign/**`); this evaluation did not modify them. All writes are under `.tmp/lift-corpus-shape/` (gitignored, untracked).
> Corpus: `corpus/assets/age/AGE.EXE__dumped.sectfix.EXE` (sha256 `1937f08628efcebbf4cdcf8fbb0c066a83b4c579cd9925ca7b441de343d3b134`, 1,746,944 bytes) and its extracted read-only view `corpus/disasm/files/AGE.EXE__dumped.sectfix.EXE.lst` (sha256 `7a7ba237ac22a9eb8469cace945530cdbe6a8230038a284e83118505e4b48a50`, 530,297 lines). Both are read-only corpus views; no corpus/data/truth/product files were changed.
> Closure input: `apps/emulator-lift/aot/closure.txt` (sha256 `1a230a2dfd2fcf5afac475de94109894b65fb9b17365258658e33b4ebf48aa7d`, 1,355 lines / 1,332 roots).
> Scope: no full build, no CTest, no `pnpm test/verify`, no mutation test. Existing precomputed reports were used where possible; independent re-reading was done only to obtain function/form/special-form classification and to check data identity. Local gitignored artifacts are labelled **local** (not committed truth).

## 0. Bottom line

1. **There is no existing target-function census.** The candidate sets use different units:
   - `apps/emulator-lift/aot/closure.txt`: **1,332 component-root EAs**, not functions. It maps to **1,253 functions** under the function-start map below; 1,250 roots are exact function starts and 82 are mid-function roots in 30 functions.
   - `age-engine` product manifest: **18 entries** at `call_depth=1` (1 attached, 17 unresolved ABI); `call_depth=2` readings 71/16/55 then 80/38/42 (attempted/attached/unresolved). This is a startup-narrow `FunctionTable` manifest, not a corpus census; no committed EA list exists.
   - WinMain direct-call closure: **53 functions at depth 1, 234 at depth 2, 1,035 at depth ∞** (7,244 / 27,003 / 101,482 instructions).
   - Whole-game: **3,813 IDA `proc` functions** (game/entry code) + **1,737 collapsed/label-only library functions** = **5,550 function groups / 359,160 instructions**.
2. **Recommendation on corpus:** use the **whole-game function-start corpus (5,550 groups)** as the primary denominator for a no-exclusion claim, reporting game/entry (3,813 / 289,147 instructions) and library/CRT/STL/Concurrency (1,737 / 70,013) separately. Do not use closure roots, the manifest, or WinMain depth-2 as the denominator; they are seeds/subsets/lower bounds. If the user explicitly adopts CRT/runtime replacement, the primary auto denominator becomes 3,813 game `proc` functions and the 1,737 library functions go to an explicit `runtime-replaced` bucket with EA+reason.
3. **Primary reading is instruction/form-level.** Treating ordinary A/B/C/E instructions — including prologue/epilogue, stack/LEA, flags/conditions, direct/typed calls and indirect control — as auto-gen candidates gives **331,500 / 359,160 = 92.30%** (game 265,654 / 289,147 = 91.87%). The remaining D/F/G forms (x87/SSE/MMX, EH/SEH/GS, string/atomic/div/system) are **27,660 / 359,160 = 7.70%** (game 23,493 / 289,147 = 8.12%) under the broad "all special local" assumption.
4. **Most of those special forms are helper candidates, not necessarily local hand-writing.** If x87/SSE/MMX/atomic/string/div/GS are emitted as C++ helper/intrinsic calls, the local-special set shrinks to EH/SEH + frame+index + alloca + trap: **3,738 / 359,160 = 1.04%** of instructions (game 2,862 / 289,147 = 0.99%) in **1,066 functions** (game 823). If x87 special/fenv state is also treated as local (local-core), it is **4,440 / 359,160 = 1.24%** in 1,210 functions. If EH/SEH is also auto/host-handled, only **295 / 359,160 = 0.08%** (frame+alloca+trap) remains local in **60 functions**. If indirect/vtable/function-pointer tables must also be locally materialized on top of the helper-rich tier, the local set is **8,103 / 359,160 = 2.26%** in 2,377 functions (local-core+indirect: 8,805 / 2.45% in 2,489).
5. **Function-level split under the local-replacement model (static candidates, not a measurement):**
   - Broad special (D/F/G local): **3,489 fully auto (62.86%) / 2,061 with local replacements (37.14%)**; game 2,326 (61.00%) / 1,487 (39.00%).
   - Helper-rich (D/G/GS helper-auto; EH+frame+alloca+trap local): **4,484 fully auto (80.79%) / 1,066 with local replacements (19.21%)**; game 2,990 (78.42%) / 823 (21.58%).
   - Helper-rich + EH/SEH auto/host: **5,490 fully auto (98.92%) / 60 with local replacements (1.08%)**; game 3,764 (98.71%) / 49 (1.29%).
   - Helper-rich + indirect tables local: **3,173 fully auto (57.17%) / 2,377 with local replacements (42.83%)**; game 2,311 (60.61%) / 1,502 (39.39%).
   - All special + indirect local: **2,459 fully auto (44.30%) / 3,091 with local replacements (55.70%)**.
   These are alternative readings of *which forms are helper-auto vs local*; the user must pin that contract. **Do not infer that the 5–10% budget means whole functions are handed off.** No new budget is claimed here.
6. **Whole-function manual/fail exceptions are not statically determined.** Every one of the 5,550 function groups contains at least one ordinary (A/B/C/E) instruction; no function is composed solely of special forms. Therefore local replacement can cover all functions in principle. Whole-function exceptions must come from decode/extent failure, unknown ABI/call plan, unhandled control flow, unhandled EH metadata, compile failure, or an explicit user decision. Current static data cannot populate that bucket; P0 must measure it. The only obvious static trap site is `sub_4EF310` (`int 3` @ `0x4EF312`, 2 instructions), which is a **local special site**, not a whole-function exception.
7. **Current `age-engine` support is evidence only, not target success.** Current output is still x86-state C++ (`r_eax`, `f_cf`, `f_zf`, `f_of`) per `docs/05-redesign/2026-12-21-lift-plan-audit.md` §1.2. The local coverage artifact (mtime 2026-12-20 15:46) reports 235/1,332 analysis, 108 ABI, 54 call-plan, 43 generated (closure-root units), but the probe/source was removed by `ccfd5f6e` (2026-12-20 16:13) and is absent at HEAD; it is stale/unreproducible. Current WinMain is still not generated/executed (`apps/age-engine/IMPLEMENTATION_STATUS.md` lines 15–18); local HEAD reading at `call_depth=2` is manifest=80 attached=38 unresolved=42, first call-plan failure at `0x4BABA0` (ArgsShape) (`FEATURE-BLOCKERS.md`, local). None of this is target instruction coverage.
8. **Confidence:** instruction/family totals high (reproduces the 2026-12-17 family totals); function counts medium (function attribution differs slightly from the old census); auto/local split low-to-medium (depends on the deferred helper-vs-local contract and on compilability that has not been measured).

## 1. Target sets: sources and assessment

### 1.1 Existing sets

| Set | Source | Unit | Size | Instructions | Assessment |
|---|---|---|---:|---:|---|
| emulator-lift closure | `apps/emulator-lift/aot/closure.txt` (committed) | component-root EA | 1,332 roots (1,355 lines; 23 comments; tags `call-target=956`, `indirect-entry=276`, `ida-fn-start=99`, `pe-entry=1`) | maps to 104,317 instructions in 1,253 functions | Component-root seed set, not a function list. 82 roots are mid-function (30 functions, mainly `_memcpy`/`_memcpy_0`, `__output_s_l`, and some game functions). The 2026-12-20 coverage design calls it a “closure-root 基线，不是‘AGE 函数全集’的声明” (`design-03-coverage-r2.md` §0.1, local). |
| age-engine product manifest (`call_depth=1`) | `build_product_function_table`; local `impl-02-bind/report.md`, `audit-03-r5.md` | FunctionTable manifest entry | 18 entries: 1 attached, 17 unresolved | not a census | Roots = PE entry + exports (AGE `_GetClassObject@4`) + caller-confirmed extra `tmain` + S2 direct-call closure depth 1 (`product_function_binding.h` lines 23–34, 85–101). Startup-narrow; no committed EA list. |
| age-engine manifest (`call_depth=2`) | local `FEATURE-BLOCKERS.md` lines 3–5 (HEAD reading) | FunctionTable manifest entry | two readings: 71/16/55, then **80/38/42** (attempted/attached/unresolved) | not a census | Still a product-startup table, not a function census. Current WinMain is not generated/executed; first call-plan failure is `0x4BABA0` (`ArgsShape`). |
| WinMain direct closure (depth 1 / 2 / ∞) | this one-off analysis (resolved direct calls only) | function start | 53 / **234** / 1,035 functions | 7,244 / **27,003** / 101,482 | Lower bound: 3,212 call/jmp direct targets unresolved; 3,249 register-indirect and 596 memory-indirect call operands. Depth 2 is only 4.2% of functions / 7.5% of instructions. |
| entry/tmain direct closure (∞) | this analysis | function start | 1,100 / 1,094 functions | 103,686 / 103,622 | Lower bound; misses indirect/vtable/table targets. |
| closure roots mapped to functions | this analysis | function start | 1,253 functions (948 proc / 303 collapsed / 2 orphan) | 104,317 | Same corpus as the committed closure, but function-level. Direct-call depth ∞ from these functions is 2,426 functions / 189,993 instructions (still lower bound). |
| **whole-game function-start corpus** | this analysis; `disasm-fn summary` reports 3,813 `.lst` procs | function group (proc / collapsed FUNCTION owner / label-only region) | **5,550** groups = **3,813 proc (game/entry)** + **1,676 collapsed** + **61 label-only** | **359,160** (game 289,147; library 70,013) | The most complete, reproducible denominator available. It includes CRT/STL/Concurrency and dead/unreachable functions. |
| historical AOT closure | `docs/03-emulator/aot-alloca-evaluation.md` line 4; `aot-gpr-ssa-evaluation.md` line 5 | component root / AOT entry / `lift_cc_*` | 3,277 roots / 35,222 entries / 10,980 functions | guest 358,525 | Historical x86 AOT closure, **not** the current `closure.txt`. Historical docs reference 3,277 roots; the current file is 1,355 lines / 1,332 roots. Do not mix these. |
| 2026-12-17 instruction census | `docs/05-redesign/2026-12-17-lift-verification/instruction-census.md` | instruction (expanded + collapsed), old A/B/C/D/E taxonomy | 359,134 instructions; 5,577 function groups in its own attribution | 359,134 | Whole-AGE corpus, not a closure-specific census. Old A/B/C/D/E is not the A–G taxonomy used here; only family totals are cross-comparable. |

**Why whole-game is the defensible denominator.** Static closure is a lower bound: the 2026-12-17 report records **21,016 call sites in the `.lst` (3,124 unresolved targets)**, **7,743 function-pointer table entries**, and **4,488 address-taken targets** (`disasm-fn summary`, run 2026-12-21). Indirect targets can enter through tables/vtables/registered callbacks, so a closure can silently drop functions and make coverage look better. Whole-game includes every IDA `proc` plus every collapsed FUNCTION owner and label-only region; every function is counted once. Runtime-replaced/manual/fail items must be explicit buckets.

**Recommendation for scope.** Freeze both numbers in P0:
- **Primary denominator:** 5,550 function groups / 359,160 instructions, with game (3,813 / 289,147) and library (1,737 / 70,013) reported separately.
- **If the user confirms CRT/runtime replacement:** auto denominator = 3,813 game/entry functions / 289,147 instructions; the 1,737 library functions / 70,013 instructions go to an explicit `runtime-replaced` bucket with EA list and reason, not to the auto count.
- **Secondary cross-checks only:** closure roots (1,253 functions), WinMain depth-2 (234), and product manifest (depth 1/2) may prioritize P1/P2 spikes; they may not replace the denominator.

## 2. Independent census (read-only, temp scripts)

### 2.1 Method and validation

Scripts (untracked, `.tmp/lift-corpus-shape/`): `census.py`, `analyze.py`, `candidates.py`, `extra.py`, `special_forms.py`, `tiers.py`. Inputs are the PE and `.lst` above. Method:

- Parse IDA `proc near/far` to `endp` (3,813 functions, matching `node tools/disasm-fn.mjs summary` → “函数 3813”).
- Parse expanded `.text` + `poly` instruction lines; skip comments, labels, directives/data lines. Re-read gives **298,301** expanded instructions vs the 2026-12-17 report's **298,275** (+26; 24 extra `push` lines with comments/`<` and 2 `poly` lines; 0.009%). Use the report's 298,275 when comparing to the old census, and this report's numbers for new A–G tables.
- Decode all **1,805** `COLLAPSED` entries from PE bytes with capstone 5.0.7, x86-32, linear from entry, stop at first undecodable byte; **60,859** instructions decoded, **0 blocks with zero decoded instructions**, matching the report's 60,859 / 175,141 bytes exactly. The report's two `_memcpy` regions still account for 1,134 undecodable bytes inside decoded blocks; this is a lower bound (resync upper bound 61,271, +412). `int3` in collapsed blocks is trailing padding (14); real trap is expanded `int 0x4EF312`.
- Attribute collapsed instructions to the declared owner (`FUNCTION` name or `CHUNK OF FUNCTION` owner); chunks map to the owner function, not a separate function. Label-only expanded code outside procs is grouped into 61 regions. This yields **5,550 function groups** vs the 2026-12-17 report's **5,577** (different label/owner grouping; proc count 3,813 and collapsed instruction count 60,859 match).
- A/B/C/D/E/F/G categories are one **primary** category per instruction, priority **G > F > D > C > E > B > A** (non-overlapping totals). Function-level `present` and family counts overlap. Old census A/B/C/D/E is a different taxonomy and is not added to these counts.

### 2.2 Totals and size distribution

| Set | Functions | Instructions | Median | p90 | p99 | Max |
|---|---:|---:|---:|---:|---:|---:|
| all groups | 5,550 | 359,160 | 27 | 133 | 687 | 6,679 |
| game/entry (`proc`) | 3,813 | 289,147 | 33 | 155 | 823 | 3,606 |
| library (collapsed + label-only) | 1,737 | 70,013 | 18 | 82 | 269 | 6,679 |

Top-10 mnemonics cover **77.79%** of all instructions (79.02% of game); top-10 forms cover **52.5%** (55.38% of game). This is a highly concentrated corpus: core value/control/stack/call forms dominate; the long tail is where special forms live.

### 2.3 Top instructions and forms

Top mnemonics (all / game / library; counts include expanded + collapsed):

| Mnemonic | all | game | library |
|---|---:|---:|---:|
| mov | 114,714 | 97,134 | 17,580 |
| push | 54,108 | 44,831 | 9,277 |
| call | 25,414 | 19,554 | 5,860 |
| lea | 17,492 | 14,299 | 3,193 |
| pop | 17,415 | 14,029 | 3,386 |
| cmp | 14,331 | 10,828 | 3,503 |
| add | 12,110 | 10,130 | 1,980 |
| test | 8,274 | 5,939 | 2,335 |
| jmp | 8,192 | 4,346 | 3,846 |
| xor | 7,324 | 5,018 | 2,306 |
| sub | 6,676 | 5,793 | 883 |
| jz | 6,026 | 5,941 | 85 |
| retn | 5,589 | 5,264 | 325 |
| jnz | 5,041 | 5,016 | 25 |
| fstp | 4,958 | 4,703 | 255 |
| fld | 4,757 | 4,497 | 260 |
| inc | 2,916 | 2,054 | 862 |
| je | 2,585 | 2 | 2,583 |
| and | 2,308 | 1,224 | 1,084 |
| jne | 2,033 | 1 | 2,032 |

Top forms (normalized operand shape; all):

| Form | Count | Share |
|---|---:|---:|
| `push(r32)` | 39,021 | 10.86% |
| `mov(r32,m_mem)` | 26,930 | 7.50% |
| `mov(r32,r32)` | 22,809 | 6.35% |
| `mov(r32,m_frame)` | 21,565 | 6.00% |
| `call(sym)` | 17,442 | 4.86% |
| `pop(r32)` | 17,411 | 4.85% |
| `mov(m_frame,r32)` | 13,623 | 3.79% |
| `mov(m_mem,r32)` | 10,676 | 2.97% |
| `push(imm)` | 9,830 | 2.74% |
| `lea(r32,m_mem)` | 9,244 | 2.57% |
| `lea(r32,m_frame)` | 8,232 | 2.29% |
| `xor(r32,r32)` | 6,985 | 1.94% |
| `add(r32,imm)` | 6,904 | 1.92% |
| `test(r32,r32)` | 6,010 | 1.67% |
| `jz(rel_sym)` | 6,002 | 1.67% |

Game-only top forms: `push(r32)` 33,031; `mov(r32,m_mem)` 23,272; `call(sym)` 16,522; `call(r32)` 3,009; `jz(rel_sym)` 5,932; `jnz(rel_sym)` 5,009. Form normalization is a shape reading, not a semantic proof.

### 2.4 A–G primary classification

**Counting rules.** Each instruction gets exactly one primary category by priority:

- **A** — residual trivial C++ value/control ops: `mov`, integer add/sub/logic/compare/test, shifts, `movzx/movsx`, `ret`, direct `jmp`, `cdq/cwde`, `nop`, `imul`, etc.
- **B** — flag/condition-dependent forms: `jcc`, `setcc`, `cmovcc`, `adc/sbb`, `rcr/rcl`, `shld/shrd`, bit-test/bit-ops, `sahf/lahf`.
- **C** — calls/ABI/shim boundary: all call instructions except those classified F/E, plus indirect `jmp`. Direct/indirect/register/memory/import call forms are recorded in §2.6.
- **D** — x87/SSE/MMX/FP/fenv/conversion: all x87 (arithmetic, compare, status, control, persistent, wait), SSE/MMX, `MXCSR`, and 80-bit `tbyte`/`xword` operand forms.
- **E** — address/stack/LEA/host-stack-in-arena: `lea`, `push`, `pop`, `leave`, `enter`, `pushfd/popfd/pushad/popad`, explicit ESP forms, `__alloca_probe` calls. **This includes prologue/epilogue and ordinary stack/call argument forms; they are auto-gen candidates, not automatic manual work.**
- **F** — EH/SEH/exception/security setup: `fs:` SEH access, calls/jumps to EH helpers (`__CxxThrowException`, `__CxxFrameHandler*`, `__EH_prolog*`, `__SEH_prolog*`, `_except_handler*`, `RtlUnwind`, `__unwind*`), and GS-cookie check calls (`sub_4E73EB`/security helpers; split as **F_GS**).
- **G** — other special forms: `rep`/string/`xlatb`, `lock`/atomic (`xadd`, `cmpxchg`, `xchg`), hard arithmetic (`div`/`idiv`/`mul`), and special system instructions (`cpuid`, `rdtsc`, `pause`, `int`, `int3`, `ud2`, `in/out`, etc.).

Primary instruction counts:

| Cat | All | % all | Game | % game | Library | % lib |
|---|---:|---:|---:|---:|---:|---:|
| A | 179,934 | 50.10 | 144,772 | 50.07 | 35,162 | 50.22 |
| B | 24,730 | 6.89 | 18,068 | 6.25 | 6,662 | 9.52 |
| C | 24,006 | 6.68 | 18,743 | 6.48 | 5,263 | 7.52 |
| D | 21,657 | 6.03 | 19,526 | 6.75 | 2,131 | 3.04 |
| E | 102,830 | 28.63 | 84,071 | 29.08 | 18,759 | 26.79 |
| F | 4,719 | 1.31 | 3,155 | 1.09 | 1,564 | 2.23 |
| G | 1,284 | 0.36 | 812 | 0.28 | 472 | 0.67 |

Function primary buckets (mutually exclusive; highest-priority category in the function):

| Cat | All | Game | Library |
|---|---:|---:|---:|
| A | 286 | 234 | 52 |
| B | 86 | 52 | 34 |
| C | 2,690 | 1,723 | 967 |
| D | 407 | 295 | 112 |
| E | 427 | 317 | 110 |
| F | 1,106 | 895 | 211 |
| G | 548 | 297 | 251 |

**Category details (instructions).** D = x87 **19,651** + SSE/MMX **1,984** + MXCSR **22** = 21,657 (matches old census x87 18,675+976 and SSE/MMX 950+1,056). F = SEH `fs:` **2,332** + EH helper calls/jmps **1,111** + GS **1,276** = 4,719. G = string/xlat **426** + atomic/lock **278** + hard arithmetic **556** + system **24** = 1,284. E = `push` 54,101 + `pop` 17,414 + `lea` 17,492 + ESP forms 13,399 + `leave` 383 + other. **E is not a manual-work count:** most `push`/`pop` are ABI argument/save forms that a typed-call emitter should eliminate.

**Function families (overlapping; “functions containing at least one”):**

| Family | All | Game | Library |
|---|---:|---:|---:|
| EH/SEH (F excluding GS; instructions or named EH helper) | 1,025 | 790 | 235 |
| GS cookie | 491 | 366 | 125 |
| x87 any | 555 | 435 | 120 |
| x87 persistent (`fnsave/frstor/fnclex/fxam/...`) | 6 | 0 | 6 |
| x87 control (`fldcw/fnstcw/fstcw`) | 52 | 16 | 36 |
| x87 status (`fnstsw/fstsw`) | 102 | 71 | 31 |
| x87 compare | 93 | 71 | 22 |
| x87 value/arithmetic/wait | 544 | 435 | 109 |
| SSE/MMX (incl MXCSR) | 62 | 28 | 34 |
| 80-bit `tbyte`/`xword` | 15 | 0 | 15 |
| atomic/lock | 181 | 22 | 159 |
| rep/string/xlat | 194 | 159 | 35 |
| div/idiv/mul | 198 | 144 | 54 |
| system special | 23 | 5 | 18 |
| real trap (`int 3` @ `0x4EF312`) | 1 | 1 | 0 |
| dynamic frame+index offset | 39 | 28 | 11 |
| `__alloca_probe` call (expanded only) | 22 | 22 | 0 |
| indirect call/jmp | 1,723 | 974 | 749 |
| direct call | 3,823 | 2,822 | 1,001 |
| import/shim call (`call ds:`) | 8 | 8 | 0 |

**Cross-check to the 2026-12-17 census** (`instruction-census.md` §1.1.2/§1.2.2/§1.6): x87 instructions 19,651 / SSE+MMX 2,006 / tbyte 32 / total call instructions 25,414 / `fs:` 2,332 all match. Differences are function attribution: 5,550 groups vs 5,577; x87 functions 555 vs 591; tbyte functions 15 vs 20. The old report's instruction-level “non-A” 6.35% and function-level non-A 1,039/5,577 = 18.6% are not a manual estimate (`instruction-census.md` §1.8); old A/B/C/D/E is not comparable to A–G.

### 2.5 Special forms/offsets: instruction counts, function spread, overlaps

These are **special-form candidates for helper or local replacement**; the contract (inline/manual snippet/helper/table/replacement) is deferred. Rows overlap.

| Form family | Instr all | % all | Functions all (game) | Note |
|---|---:|---:|---:|---|
| Ordinary A/B/C/E (includes prologue/epilogue, stack/LEA, flags, direct calls, indirect control) | 331,500 | 92.30% | 5,550 (3,813) | Auto-gen candidates. Indirect call/jmp subset is 4,365 / 1,723 (974 game). |
| EH/SEH setup (`fs:` + EH helper calls) | 3,443 | 0.96% | 1,022 (790) | Local-replacement or host-EH candidate; 3 additional named EH helpers have no matching instruction (family table 1,025). |
| GS cookie | 1,276 | 0.36% | 491 (366) | Helper-auto candidate; overlaps EH in 1,299-function union. |
| x87 value/arith/compare/wait | 19,026 | 5.30% | 544 (435) | x87→double/helper candidate. |
| x87 special (control/status/persistent) | 625 | 0.17% | 145 (83) | fenv/rounding/state candidate; `fldcw/fnstcw` idioms vs persistent state still to pin. |
| SSE/MMX incl MXCSR | 2,006 | 0.56% | 62 (28) | Intrinsic/helper candidate; all game instances are MMX (28 functions), SSE is library. |
| 80-bit `tbyte`/`xword` | 32 | 0.01% | 15 (0) | Local/CRT candidate; all game 0. |
| atomic/lock | 278 | 0.08% | 181 (22) | Helper or local candidate. |
| rep/string/xlat | 426 | 0.12% | 194 (159) | Helper (memcpy/memset/loop) or local candidate. |
| div/idiv/mul | 556 | 0.15% | 198 (144) | Helper or local candidate. |
| system/trap | 24 | 0.01% | 23 (5) | Local candidate: `int3` padding 14, real `int 3` at `0x4EF312`, `cpuid` @`0x43AC37`, `pause`, `rdtsc`. |
| dynamic frame+index offsets (`[ebp+reg...]`, `[esp+reg...]`) | 255 | 0.07% | 39 (28) | Local offset handling candidate; subset of A/E; formulaic offsets are ordinary. |
| `__alloca_probe` call | 39 expanded (49 full) | 0.01% | 22 expanded (31 full; game 22 expanded) | Local/stack helper; subset of E. |
| `lea` of frame address (`lea r,[ebp+...]`) | 8,232 | 2.29% | 1,783 (1,467) | Address-taking candidate; auto-gen with host-stack-in-arena, not automatically local manual. |
| special ESP forms (from 2026-12-17 report) | `and esp,imm` 14; `mov esp,<non-ebp>` 21; fuzzy-sp 2 business + 3 CRT | small | — | Local/stack-form candidates; ordinary `push/pop/sub esp` prologue/epilogue are auto-gen candidates. |
| indirect call/jmp | 4,365 | 1.22% | 1,723 (974) | Dynamic typed dispatch/table candidate; subset of C; not necessarily local hand-writing. |

**Union readings (overlaps removed):**

| Set | Instr all | % all | Functions all | Instr game | % game | Functions game |
|---|---:|---:|---:|---:|---:|---:|
| D+F+G (broad special: x87/SSE/MMX + EH/SEH/GS + string/atomic/div/system) | 27,660 | 7.70 | 2,061 | 23,493 | 8.12 | 1,487 |
| Local-core (EH + x87 special + MXCSR + tbyte + system + frame+index + alloca + trap) | 4,440 | 1.24 | 1,210 | 3,369 | 1.17 | 891 |
| EH + frame+index + alloca + trap (helper-rich local) | 3,738 | 1.04 | 1,066 | 2,862 | 0.99 | 823 |
| frame+index + alloca + trap (EH also auto) | 295 | 0.08 | 60 | 277 | 0.10 | 49 |
| Local-core + indirect | 8,805 | 2.45 | 2,489 | 6,522 | 2.26 | 1,543 |
| All special + indirect (D/F/G + frame+alloca+indirect) | 32,313 | 9.00 | 3,091 | 26,916 | 9.31 | 1,963 |

### 2.6 Calls, ABI/shim, and indirect dispatch

Call instructions = **25,414** (all): direct regular 19,628; indirect register 2,924; indirect memory 968; EH-helper direct 567; GS-cookie direct 1,275; alloca-probe direct 39; import/shim 13. `jmp` instructions = 8,192: direct 7,174; indirect 473; EH-helper 544; GS 1.

- A separate target-resolution pass maps **18,290** call operands to function starts, **54** to a containing function, and leaves **3,212** direct targets unresolved; 3,249 operands are register-indirect and 596 memory-indirect. These are the resolver's operand classes and differ slightly from the call-form counts above (e.g., 2,924 vs 3,249 register-indirect); use the call-form table for instruction shapes and this paragraph for target-resolution coverage. `disasm-fn summary` (expanded `.lst` only) reports 21,016 call sites, 3,124 unresolved targets, 6,778 direct edges, 7,743 function-pointer table entries, 4,488 address-taken targets. The difference is collapsed-block calls and the resolver's symbol/EA mapping.
- **Import thunks must be counted as functions.** A current local `age-engine` probe reading (`FEATURE-BLOCKERS.md`, HEAD) scans **331** executable `FF 25 [IAT]` thunks / **310** IAT slots. Direct calls to those thunks look like ordinary direct calls; the thunk body is an indirect `jmp`. Counting only the 13 `call ds:` sites would undercount the shim boundary by ~25×.
- **Indirect/vtable/function-pointer:** 4,365 indirect call/jmp instructions (2,924 reg calls + 968 mem calls + 473 indirect jmps) in 1,723 functions; 974 game functions. Dynamic typed dispatch is allowed; do not require static object/vtable target resolution or FFI/arbitrary-argument dispatch. The typed ABI/function-pointer/vtable table is still a site-level manual/helper candidate where dynamic dispatch cannot be emitted from a typed signature.

### 2.7 Current `age-engine` evidence (not target success)

- Current generator output is x86-level: `m1b_lowering_probe.cpp` expects `r_eax`, `r_ecx`, `r_edx`, `f_cf`, `f_zf`, `f_of`; `m1b_regression_probe.cpp` checks `if (f_cf) goto` etc. (`docs/05-redesign/2026-12-21-lift-plan-audit.md` §1.2). The audit confirms the Action IR/pass pipeline is an x86-state translator; it is not the true-C++ target.
- The local coverage artifact `apps/age-engine/out/coverage/closure-coverage.json` (mtime 2026-12-20 15:46, gitignored) reports denominator 1,332 roots, analysis 235, ABI 108, call-plan 54, generated 43; buckets: extent incomplete 142, analyze failed 955, ABI failed 127, call-plan failed 54, generate failed 11. The probe/source/target that produced it was removed in `ccfd5f6e` (2026-12-20 16:13); it is not reproducible at HEAD. Earlier logs show different readings (e.g., generated=2 in `impl-03-coverage-real.log`), confirming artifact drift. Do not use it as a coverage reading of the true-C++ emitter.
- Current WinMain: product binding depth 1 = 18/1/17; depth 2 = 71/16/55 then 80/38/42 at HEAD; WinMain still not generated/executed; first call-plan failure at `0x4BABA0` (`ArgsShape`), 2 global function pointers + `GetProcAddress` fail closed; `age-engine-03-real-this-target` has 9 CHECK failures at HEAD (`FEATURE-BLOCKERS.md`, local; `IMPLEMENTATION_STATUS.md` lines 15–18). This is evidence of feature/ABI gaps, not target coverage.

## 3. Instruction-level auto coverage and function-level splits

No true-C++ emitter exists yet; these are **static candidate readings**, not measurements. Ordinary A/B/C/E instructions (including prologue/epilogue, stack/LEA, flags, direct/typed calls, indirect control) are auto-gen candidates. Special-form instructions are classified per the scenario; a special site may be covered by a C++ helper/intrinsic (auto) or by local replacement, depending on the deferred contract. Whole-function fail exceptions are separate and are not included in these static splits.

### 3.1 Instruction-level auto coverage scenarios

| Auto-gen assumption | Auto instr all | % all | Local-special instr all | Auto instr game | % game | Local-special game |
|---|---:|---:|---:|---:|---:|---:|
| Ordinary only (D/F/G local) | 331,500 | 92.30 | 27,660 | 265,654 | 91.87 | 23,493 |
| D/G/GS helper-auto; EH + frame+alloca+trap local | 355,422 | 98.96 | 3,738 | 286,285 | 99.01 | 2,862 |
| Above + EH/SEH auto/host; frame+alloca+trap local | 358,865 | 99.92 | 295 | 288,870 | 99.90 | 277 |
| D/G/GS helper-auto + indirect tables local (EH+frame+alloca+trap+indirect) | 351,057 | 97.74 | 8,103 | 283,132 | 97.92 | 6,015 |
| All special + indirect local (conservative) | 326,847 | 91.00 | 32,313 | 262,231 | 90.69 | 26,916 |

- These ranges are the static shape answer to the revised metric: **instruction-level auto coverage is ~92% even with no FP/vector/special helpers; ~98–99% with helper support for x87/SSE/MMX/atomic/string/div/GS; and ~99.9% if EH/host-EH also handles the EH setup.** The remaining local-special share depends on the user's contract (which forms are helper-auto vs locally replaced), not on a whole-function hand-off budget. No new budget is claimed.
- The 5–10% number cannot be read as "5–10% of functions fully manual." Under the local-replacement model, ordinary prologue/epilogue/body instructions remain auto for essentially every function; the equivalent question is the **instruction/share of local-special sites** and the **function spread** in §3.2.

### 3.2 Function-level split (fully auto / contains local replacements / whole-function TBD)

| Special definition (local candidates) | Fully auto all | Contains local all | Fully auto game | Contains local game |
|---|---:|---:|---:|---:|
| Broad D/F/G (no helper) | 3,489 (62.86%) | 2,061 (37.14%) | 2,326 (61.00%) | 1,487 (39.00%) |
| Helper-rich: EH+frame+alloca+trap | 4,484 (80.79%) | 1,066 (19.21%) | 2,990 (78.42%) | 823 (21.58%) |
| Helper-rich + EH auto: frame+alloca+trap | 5,490 (98.92%) | 60 (1.08%) | 3,764 (98.71%) | 49 (1.29%) |
| Helper-rich + indirect local (EH+frame+alloca+trap+indirect) | 3,173 (57.17%) | 2,377 (42.83%) | 2,311 (60.61%) | 1,502 (39.39%) |
| All special + indirect local | 2,459 (44.30%) | 3,091 (55.70%) | 1,850 (48.52%) | 1,963 (51.48%) |

- **Whole-function manual/fail exceptions: TBD.** Every function has ordinary instructions (the ordinary set appears in all 5,550 functions), so no function is 100% special by these categories. Whole-function exceptions must be measured from decode/extent failure, unknown ABI/call plan, unhandled CFG/EH metadata, compile failure, or explicit user exclusion. P0 must populate this bucket; it is not implied by the static special counts.
- The top static trap site `sub_4EF310` (`int 3` @ `0x4EF312`, 2 instructions) is a local special site, not a whole-function exception.
- Function-level fully-auto rates range from ~44% (all special local) to ~99% (only frame/alloca/trap local). The original 90–95% **function-level fully-auto** target can only be evaluated after the helper-vs-local contract is pinned; the revised primary metric is the instruction/form-level coverage above.

### 3.3 High-count/high-complexity outliers

- Size: `sub_4B06D0` 0x4B06D0 (3,606), `sub_447810` 0x447810 (2,949), `sub_469260` 0x469260 (1,857), `sub_441E10` 0x441E10 (1,829), `sub_43E9F0` 0x43E9F0 (1,783), `sub_444350` 0x444350 (1,761), `sub_45FF00` 0x45FF00 (1,757).
- x87-heavy: `sub_4CE040` 0x4CE040 (962 x87 / 1,200 instructions), `sub_4CCFB0` 0x4CCFB0 (682 / 1,103), `sub_4DBAE0` 0x4DBAE0 (664 / 1,159), `sub_49AA30` 0x49AA30 (630 / 1,137), `sub_49CC10` 0x49CC10 (575 / 990), `sub_4A07F0` 0x4A07F0 (573 / 932), `sub_4B06D0` (489 / 3,606).
- Call-heavy: `sub_43E9F0` (274 calls), `sub_4B06D0` (247), `sub_494220` 0x494220 (219), `sub_492CB0` 0x492CB0 (160), `sub_491880` 0x491880 (152), `_WinMain@16` 0x4BA890 (146 calls / 914 instructions).
- EH-heavy top: `sub_469260` (1,857), `sub_43E9F0` (1,783), `sub_45FF00` (1,757), `sub_4675A0` 0x4675A0 (1,751), `sub_4634B0` 0x4634B0 (1,679), `sub_466000` 0x466000 (1,443), `sub_494220` (1,371), `sub_462040` 0x462040 (1,370).
- `sub_4EF310` 0x4EF310 (2 instructions, real `int 3` @ `0x4EF312`); `cpuid` @ `0x43AC37` in `sub_43AC00`; `pause` sites `sub_481BC0`/`sub_481D10`/`sub_4828E0`.

These are priority sites for P1 spike / local-replacement rule design; they are not automatically whole-function manual entries.

## 4. Candidate local special sites and function spread

**Site/family counts** are in §2.5. The full per-function reason flags are in `.tmp/lift-corpus-shape/manual_candidates.tsv` (5,550 rows; columns include EA, name, kind, size, reasons, and x87/SSE/G/D/C/F counts; reasons now include `frame_index_offset` and `alloca_probe`). The script `special_forms.py` and `tiers.py` reproduce the offset/union readings.

**Examples of functions that would contain local replacements if their family is not helper-auto** (not whole-function manual):
- Non-EH hard candidates under no-helper SSE/MMX/atomic/system/trap: 47 game functions (1.23% of 3,813); top: `sub_44C900` 0x44C900 (288, SSE/MMX), `sub_44CC70` 0x44CC70 (287), `sub_44D850` 0x44D850 (176), `sub_44DA60` 0x44DA60 (176), `sub_44AD70` 0x44AD70 (167), `sub_44AF60` 0x44AF60 (167), `sub_44DE30` 0x44DE30 (158), `sub_44D190` 0x44D190 (155), `sub_4500E0` 0x4500E0 (151), `sub_450290` 0x450290 (151), `sub_4828E0` 0x4828E0 (65, atomic/system/indirect), `sub_481D10` 0x481D10 (63), `sub_481BC0` 0x481BC0 (44), `sub_4EF310` 0x4EF310 (2, real trap).
- EH/SEH functions (if EH is local special): 790 game / 235 library, e.g. `sub_469260` (1,857), `sub_43E9F0` (1,783), `sub_45FF00` (1,757), `sub_4675A0` (1,751), `sub_4634B0` (1,679), `sub_466000` (1,443), `sub_494220` (1,371), `sub_462040` (1,370), `sub_492CB0` (1,339), `sub_410160` 0x410160 (1,301), `sub_415640` 0x415640 (1,203), `sub_412290` 0x412290 (1,147), `sub_491880` (1,050), `_WinMain@16` 0x4BA890 (914).
- Dynamic frame+index offsets: 39 functions / 255 instructions; examples include `sub_4CA280` (10 non-exact roots, closures), `sub_4C7220`, `_memcpy_0` 0x4E78E0, `_memcpy` 0x4E74B0, `__output_s_l` 0x502E9A; full list in TSV.
- tbyte/xword 15 library functions (e.g. `start_0` 0x4E7F8D, `start_1` 0x4E80CD, `_acos` 0x4EEE60, `__ffexpm1` 0x4F2656, `__set_statfp` 0x505CE0); x87 persistent 6 (`__fpmath` 0x4E7F38, `__trandisp1` 0x4F2550, `__trandisp2` 0x4F25B7, `_usepowhlp` 0x4F3635, `__clrfp` 0x505CA4, `start_1`); MXCSR 18 (`_modf` 0x4E7D90, `_ceil` 0x4EA1E0, `_floor` 0x4ED080, `_pow` 0x4E8030, `__control87` 0x510D62, …); SSE 34 (`_memcpy` 0x4E74B0, `_memset` 0x4E7400, `_modf`, `_cos`, `_sin`, `_log`, `_atan`, `_exp`, `_acos`, `__ftol2_sse` 0x4E82C0, `start_7` 0x4E9CBF, `start_8` 0x4E9DEF, …).
- Whole-function manual/fail exceptions: none identified statically; see §3.2. The current `age-engine` failure buckets (extent/analyze/ABI/call-plan/generate) are **not** the target whole-function bucket; they are the x86 pipeline's failure modes.

## 5. Data quality and limits

- **Committed vs gitignored/absent.**
  - Committed: `docs/05-redesign/**` reports/designs, `apps/emulator-lift/aot/closure.txt`, age-engine source/tests, corpus lockfile/zip. The extracted `.lst`/PE and `.tmp/` evidence are local/gitignored; `.lst` and PE are deterministic views of pinned assets, but they are not committed files.
  - Gitignored/local: `.tmp/lift-redesign/tools/*` (older audit artifacts; `13-expanded.json` has the audit's 298,008 expanded instructions, not the corrected 298,275), `.tmp/age-engine/winmain-evidence/*` (local task evidence), `apps/age-engine/out/coverage/*.json` (1.05 MB and 132 MB; stale).
  - Absent: `.tmp/redesign-verify/instruction-census/*` (the report's C1–C3 scripts/raw outputs are not on this machine); `apps/age-engine/tests/coverage_probe.cpp` and its CTest/target (removed by `ccfd5f6e`); a committed per-function target list; a committed EA list for the product manifest; a current coverage measurement.
- **Same closure/PE?** The 2026-12-17 instruction census, the coverage JSON, and this census all identify PE sha `1937f086…`; `.lst` sha `7a7ba237…`; closure sha `1a230a2d…`. The closure count/identity is consistent (1,332 roots). However, the 2026-12-17 census is whole-AGE, not closure-scoped; the coverage JSON is closure-root-scoped but uses the removed/stale pipeline; the current closure.txt is not the historical 3,277-root closure referenced by several `docs/03-emulator` AOT evaluations.
- **Function boundaries.** `.lst` has 3,813 IDA `proc` starts (game/entry), 1,805 collapsed entries (1,683 FUNCTION + 122 CHUNK, 175,141 bytes), and label-only CRT code. This analysis attributes chunks to their declared owner and groups label-only code into 61 regions, giving 5,550 function groups; the old census gave 5,577 groups under a different label attribution. The function list is therefore **not a single committed truth**; P0 must freeze and hash one. 82 closure roots are mid-function; they are not new functions.
- **Instruction counts.** Re-read expanded total 298,301 vs report 298,275 (+26; parser line-classification difference); collapsed 60,859 matches exactly; total 359,160 vs 359,134. The report itself notes multiple historical totals (`298,008/298,275/298,294/299,228/359,134/359,801`) and says they must not be cross-cited (`summary.md` line 41). Use one parser and one scope per P0 table; this report uses 359,160 for new A–G/tier tables and cites old 359,134 only for cross-check. One duplicate EA (`0x5C3000`) appears in the re-read instruction stream; union counts in `tiers.py` use row indices, category counts use rows, so they are consistent to ±1 at most.
- **Collapsed decode limit.** Stop-at-first-undecodable leaves 1,134 bytes (2×567 in `_memcpy`/`_memcpy_0`); resync gives 61,271 instructions (+412) and 4 undecoded bytes. The real instruction count is between 359,134 and 359,546 (plus resync `in/sal/pushal/int3` data noise). A CFG-aware decode was not done; the collapsed lower bound is not a complete coverage number.
- **Missing/unknown data.** No per-function ABI/typed-signature census; no static vtable/function-pointer target map; no per-function EH metadata join; no shim/thunk per-EA list beyond the 331/310 count; no compile/link result for any generated true-C++; no current coverage measurement; no whole-function-fail bucket for the true-C++ emitter; the manual-code contract (inline snippet vs helper vs table vs replacement function) is deliberately deferred. Current age-engine readings (18/1/17, 71/16/55, 80/38/42, 43/1,332 etc.) are local snapshots, not pinned data, and the coverage probe is gone.
- **Current `age-engine` tests cited in the audit are not target evidence.** The `m1b_*` generation tests cited in `2026-12-21-lift-plan-audit.md` §1.2 expect x86 state (`r_eax`, `f_cf`, etc.); current coverage/Action pipeline readings are not true-C++ coverage. Do not reuse them as target success.

## 6. Minimal P0 coverage measurement spec (one-off report; no new pass/ledger/registry)

**Goal:** freeze a denominator and function-start list; measure **instruction/form-level auto coverage** and the function-level split (fully auto / contains local replacements / whole-function manual-or-fail), with an explicit site list. Run as a temporary read-only script/report, not a persistent subsystem. Do not design the manual-code contract in P0; only identify/count/classify sites.

1. **Inputs and identity.** Record PE sha256, `.lst` sha256, closure sha256 (if used), HEAD, date, host platform/compiler if compiling. Freeze the function-start list and its hash before measuring. Reject measurements whose function list is not derived from the pinned corpus.
2. **Denominator.** Use **5,550 function groups** (3,813 IDA `proc` + 1,676 collapsed FUNCTION owners + 61 label-only regions); chunks map to owner; mid-function roots are not functions. Report game/entry (3,813) and library (1,737) separately. If the user pre-declares CRT/runtime replacement, primary auto denominator = 3,813 game functions; the 1,737 library functions go to `runtime-replaced` with EA+reason. Every denominator function gets exactly one function-level outcome; no silent drops, no merging/splitting after measurement.
3. **Per-instruction / per-site record.** EA, function EA, mnemonic/form/operands, instruction category A–G, correctness-critical form flags (EH/SEH, GS, x87 value/special, SSE/MMX, MXCSR, tbyte, atomic, string, div, system/trap, dynamic frame+index offset, alloca, indirect/vtable/function-pointer, `lea` of frame address, special ESP form), whether the site is ordinary A/B/C/E (prologue/epilogue/stack/LEA/flags/direct/typed call), and whether a C++ helper or local replacement applies. Mark the manual form as TBD unless the user has pinned it.
4. **Outcomes.**
   - **Instruction/site:** `auto-emitted` (ordinary C++ value/control/typed call/prologue/epilogue, or helper/intrinsic if the contract counts it as auto) vs `local-replacement` (special site) vs `not-lowered` (whole-function failure).
   - **Function:** `fully-auto` (no local-replacement sites), `contains-local-replacements` (one or more special sites; rest of the function — including prologue/epilogue — is auto-generated), `whole-function-manual-or-fail` (function not generated at all: decode/extent failure, unknown ABI/call plan, unhandled CFG/EH metadata, compile failure, or explicit user exclusion), `runtime-replaced` (pre-declared CRT/runtime). A function with local replacements is **not** a whole-function manual exception.
5. **Metrics.**
   - **Primary: instruction-level auto coverage I** = auto-emitted instructions / all target instructions (expanded + collapsed, per the pinned parser). Report local-replacement instruction share, not-lowered share, and helper-auto vs local breakdown.
   - **Function-level:** fully-auto count/share; contains-local-replacements count/share; whole-function manual-or-fail count/share; runtime-replaced count/share. Report function-level **with and without local replacement** so both the original "whole-function auto" reading and the clarified local-replacement reading are visible.
   - Report local-replacement **site count** and **function spread** (how many functions each form touches), overlaps, and instruction counts; report fully auto vs contains-local split under each assumed helper/local contract.
   - Report median/p90/p99/max function size and the largest outliers; report per-family instruction/function shares.
   - Prologue/epilogue and ordinary instructions count as auto-gen candidates, not as local-special sites unless a specific prologue instruction is itself special (e.g., EH registration, dynamic frame offset, non-standard stack probe).
6. **Manual/local-replacement list format (contract deferred).** One row per **site**: function EA/name, site EA, mnemonic/form/operand, reason family, instruction count, function spread, helper/local/table candidate (TBD allowed), typed ABI signature, status (`local replacement TBD`, `helper-auto`, `runtime-replaced`, `not-lowered`). Roll up per function: fully auto / contains local / whole-function. Do not prescribe the manual-code form in P0.
7. **Wrappers/thunks/shims.** Every import thunk (`FF 25 [IAT]`; 331 thunks/310 slots) and wrapper is a function and gets an outcome; its local/helper sites are counted. Direct calls to thunks and shim call sites are counted; shim runtime implementations are outside the auto denominator and reported as a separate typed-boundary inventory. Do not exclude thunks as “not real functions.”
8. **Indirect/vtable/function-pointer.** Count indirect sites, function-pointer table entries (7,743) and address-taken targets (4,488); typed dynamic dispatch counts as auto only if emitted. Do not require static object/vtable target resolution or FFI/arbitrary-argument dispatch. List manual/helper vtable/function-pointer tables with EA/signature; do not silently drop unidentified targets or shrink the denominator.
9. **Anti-gaming.**
   - Freeze the denominator/function list before measuring; publish hash and counts by bucket; all buckets sum to the denominator.
   - No silent dropping of hard functions or special sites; no moving a site from local to auto without emitted C++ (and compile proof when applicable); no partial function auto; no abort/skip-as-success; no stale `out/` artifacts; no x86-state codegen as target success.
   - Report both instruction-level and function-level numbers and both fully-auto and contains-local-local-replacement splits; show manual/local site instruction share and function spread; show overlaps and outliers.
   - Any scope exclusion (EH/SEH, CRT/library, thunks, system instructions, indirect tables) must be pre-declared by the user, counted in its own bucket, and excluded from any 90–95% claim. If EH/SEH or library is excluded, the report must say the claim applies to the remaining scope, not the whole corpus.
   - No new persistent pass/ledger/registry; no aggregate readings pinned in tests; this is a one-off report.
10. **P0 deliverable (1–2 days).** One report with identity; frozen denominator/function-start hash; instruction-level auto coverage and local/helper split; function-level fully-auto/contains-local/whole-function split; special-form table with instruction counts, function spread, overlaps; manual site/function lists; data gaps; commands/date/HEAD; confidence. Review before any P1/P2 effort estimate.

## 7. Confidence and open decisions

**Confidence**
- High: instruction/family totals (x87 19,651, SSE/MMX 2,006, calls 25,414, fs: 2,332, collapsed 60,859), corpus hashes, closure root count, current-support evidence.
- Medium: function grouping (5,550 vs 5,577; x87 555 vs 591; tbyte 15 vs 20), closure-root-to-function mapping, EH function union (detected by instructions/names, not EH metadata), dynamic-offset pattern matching (only `[ebp/esp + register]` forms; address-escaped locals are not fully counted).
- Low-to-medium: auto/local split and function fully-auto readings; they depend on the deferred helper-vs-local contract and on compile/ABI evidence that does not exist yet.

**Open decisions that change the readings (not a budget request)**
1. Which special forms are **C++ helper/intrinsic auto** vs **local replacement**: EH/SEH setup, GS, x87 special/fenv/MXCSR/80-bit, x87 value/compare, SSE/MMX, atomics, rep/string, div/idiv/mul, system/trap, dynamic frame+index offsets, alloca/ESP special forms, indirect/vtable/function-pointer tables?
2. Denominator: whole-game 5,550 or game-only 3,813 with library runtime-replaced? This changes both instruction and function shares.
3. What counts as **whole-function manual/fail** vs **contains local replacements**: decode/extent failure, unknown ABI, unhandled CFG/EH metadata, compile failure, or explicit exclusion?
4. Typed ABI/call-plan coverage for 25,414 calls and the indirect/vtable/function-pointer sites. This is unmeasured and is the main P1/P2 risk after the special-form contract.
5. Is the target corpus whole-game or a reachable closure? Recommendation: whole-game; if closure, define indirect/table closure and report it as a lower bound.
6. Concrete local-manual code form (inline snippet/helper/table/replacement) is deliberately deferred; P0 only identifies/counts/classifies sites.

---

### Appendix A — Commands / readings (2026-12-21)

```text
git rev-parse HEAD                         -> 6a889a405c5ded8a8022be10298708d25c9bf4f2 (main)
node tools/disasm-fn.mjs summary           -> functions 3813 (C 3798), call sites 21016, unresolved 3124,
                                              direct edges 6778, function-pointer table entries 7743,
                                              address-taken 4488, collapsed 1805 blocks / 175141 bytes
node tools/disasm.mjs --stats              -> lst 530297 lines; .text 0x401000-0x51c600; .data 0x51d000
python .tmp/lift-corpus-shape/census.py    -> proc 3813, collapsed 1805 blocks / 60859 insns,
                                              expanded 298301, total 359160, function groups 5550
python .tmp/lift-corpus-shape/analyze.py   -> target sets / A-G / call forms / scenarios
python .tmp/lift-corpus-shape/candidates.py-> family/manual candidate counts and TSV
python .tmp/lift-corpus-shape/special_forms.py -> frame-index/lea/esp/alloca/indirect counts
python .tmp/lift-corpus-shape/tiers.py     -> instruction/function tier unions
Get-FileHash (PE/lst/closure)              -> hashes as recorded above
```

No build, CTest, `pnpm test/verify`, or mutation test was run. Only read-only parsing and temp writes under `.tmp/lift-corpus-shape/`.

Derived temp files for audit/repro: `census_summary.json`, `functions.tsv` (5,550 function rows), `insns.tsv` (359,160 instruction rows), `targets_summary.json` (sets/scenarios/forms), `manual_candidates.tsv` (5,550 rows with family reasons incl. `frame_index_offset`/`alloca_probe`), and the scripts listed above.

### Appendix B — Key source anchors

- `docs/05-redesign/2026-12-17-lift-verification/instruction-census.md` §0, §1.1.2 (totals), §1.2.2 (old A/B/C/D/E and E classes), §1.6 (x87/SSE/tbyte), §1.7–§1.8.
- `docs/05-redesign/2026-12-17-lift-verification/summary.md` §1 (instruction-coverage row) and §3 (multi-total warning).
- `docs/05-redesign/2026-12-21-lift-technical-plan-revision.md` §0.1 (90–95% target), §2.2–2.3 (typed calls/fenv), §5 (P0).
- `docs/05-redesign/2026-12-21-lift-plan-audit.md` §1.2 (current x86-state codegen), §2.1/§2.3 (required/missing).
- `apps/age-engine/README.md` lines 3–6 (current target) and `IMPLEMENTATION_STATUS.md` lines 15–18 (WinMain not generated).
- `apps/age-engine/src/build/product_function_binding.h` lines 23–34, 85–101 (closure/manifest scope).
- `apps/emulator-lift/aot/closure.txt` lines 1–23 (component-root basis and tag semantics).
- Local (gitignored): `.tmp/age-engine/winmain-evidence/design-03-coverage-r2.md` §0 (closure-root baseline; probe design); `.tmp/age-engine/winmain-evidence/FEATURE-BLOCKERS.md` lines 3–5 (current WinMain failure/manifest readings); `.tmp/age-engine/winmain-evidence/impl-02-bind/report.md` lines 152–154 (manifest 18/1/17); `apps/age-engine/out/coverage/closure-coverage.json` (stale artifact).
